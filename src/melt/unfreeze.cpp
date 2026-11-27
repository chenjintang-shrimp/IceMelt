#include "melt/unfreeze.h"

#include <windows.h>

#include <vector>

#include "raw/ntfs_tool.h"
#include "raw/win_disk.h"
#include "reg/hive.h"
#include "reg/reg_edit.h"
#include "reg/targets.h"
#include "util.h"

namespace icemelt
{
	namespace
	{
		constexpr const wchar_t *kDefaultSysName = L"WinDisk_x64.sys";
		constexpr const wchar_t *kSystemVolume = L"\\\\.\\C:";
		// 卷内路径（ntfscp 的 dest 参数，相对卷根；与原作者 ReplaceFileNTFS 的构造方式一致）
		constexpr const wchar_t *kNtfsSystemHive = L"\\Windows\\System32\\config\\SYSTEM";
		// SYSTEM hive 的备份副本。Windows 在 RegBack 下留一份（Win7 有；Win10 1803 起默认清空），
		// 启动修复做"修复"时会拿它比对/还原 —— 所以这一组文件的代数必须一致（见第 8b 步）。
		constexpr const wchar_t *kHiveBackupWin32 =
				L"C:\\Windows\\System32\\config\\RegBack\\SYSTEM";
		constexpr const wchar_t *kNtfsHiveBackup =
				L"\\Windows\\System32\\config\\RegBack\\SYSTEM";

		struct Log
		{
			MeltResult *result; // 可为空：只有 sink 的日志也是合法的（例如把 kdu 输出收进一个字符串）
			MeltLogger  sink;

			void operator()(const std::wstring &line) const
			{
				if (result) result->log.push_back(line);
				if (sink) sink(line);
			}

			void step(const std::wstring &line) const
			{
				(*this)(FormatW(L"[*] %ls", line.c_str()));
			}

			void ok(const std::wstring &line) const
			{
				(*this)(FormatW(L"[+] %ls", line.c_str()));
			}

			void warn(const std::wstring &line) const
			{
				(*this)(FormatW(L"[!] %ls", line.c_str()));
			}
		};

		std::wstring Fail(const std::wstring &what, const std::wstring &error)
		{
			return FormatW(L"[x] %ls: %ls", what.c_str(), error.c_str());
		}


		std::filesystem::path DefaultHivePath()
		{
			std::vector<wchar_t> temp(MAX_PATH);
			const DWORD          need = ::GetTempPathW(
				static_cast<DWORD>(temp.size()),
				temp.data());
			const std::filesystem::path dir = (need > 0 && need < temp.size())
				                                  ? std::filesystem::path(temp.data())
				                                  : std::filesystem::path(
					                                  L"C:\\Windows\\Temp");
			return dir / "icemelt-system.hive";
		}

		// 跑 `kdu -dse 0`。本函数只负责把 kdu 拉起来并如实转发输出 —— **不判定 DSE 是否
		// 真被解开**：判据是调用方随后的重新装载（见 win_disk.h::DriverLoad）。
		//
		// 两个实现要点：
		//   * kdu 的退出码不可靠 —— 它的 ControlDSE 回调返回的是不同 provider 各自的 BOOL，
		//     失败路径也可能返回 0。所以这里只检查进程是否跑起来、输出原样进日志。
		//   * kdu 需要与它同目录的 drv64.dll（provider 数据库）。缺了它 kdu 会退回 Hamakaze 里
		//     那份空的内嵌表，输出 `Provider: "(null)"` + `Driver resource id cannot be found`，
		//     然后静默什么都不做 —— 所以这里先显式检查 drv64.dll，把这种情况变成一条明确的错误。
		bool RunKduDseOff(
			const std::filesystem::path &exeDir,
			const Log &                  log,
			std::wstring &               error)
		{
			std::filesystem::path kdu = exeDir / L"kdu.exe";
			if (!icemelt::PathIsRegularFile(kdu))
			{
				const std::filesystem::path found = ResolveTool(L"kdu.exe");
				if (found.empty())
				{
					error =
							L"kdu.exe not found (looked next to icemelt.exe, then <exeDir>/tools, then PATH)";
					return false;
				}
				kdu = found;
			}

			const std::filesystem::path db = kdu.parent_path() / L"drv64.dll";
			if (!icemelt::PathIsRegularFile(db))
			{
				error = FormatW(
					L"drv64.dll is missing next to %ls -- kdu would silently do nothing "
					L"without its provider database",
					kdu.filename().c_str());
				return false;
			}

			log.step(FormatW(L"running: %ls -dse 0", kdu.filename().c_str()));
			int          exitCode = -1;
			std::wstring output;
			if (!RunTool(kdu, L"-dse 0", exitCode, output))
			{
				error = FormatW(L"failed to run %ls", kdu.filename().c_str());
				return false;
			}
			log.step(
				FormatW(
					L"kdu -dse 0 exited with %d (its exit code is not a DSE verdict)",
					exitCode));
			// kdu 的输出按行进日志（它的诊断信息对判断失败原因有用）
			size_t begin = 0;
			while (begin < output.size())
			{
				const size_t end = output.find(L'\n', begin);
				std::wstring one(
					output,
					begin,
					end == std::wstring::npos ? std::wstring::npos : end - begin);
				while (!one.empty() && (one.back() == L'\r' || one.back() == L' ')) one.
						pop_back();
				if (!one.empty()) log.step(one);
				if (end == std::wstring::npos) break;
				begin = end + 1;
			}
			return true;
		}


		// 写回前的 $LogFile 状态守卫：RW 挂载（ntfscp -f）在重启页 v2.0 时被 libntfs-3g
		// **无条件拒绝**（"Windows 持有缓存元数据"：fast startup / 休眠 / 掉电后的状态，
		// volume.c 对 EPERM 连 NTFS_MNT_RECOVER 都绕不过）。与其让 ntfscp 在 preflight
		// 里摔一个 exit 1，不如把状态在动手之前显式报出来并指路。
		// 只读挂载，一个字节都不写。
		bool LogfileStateGuard(
			WinDiskDevice &   device,
			const VolumeInfo &vol,
			const Log &       log)
		{
			std::wstring state;
			if (!NtfsLogState(device.raw(), vol, state))
			{
				log.warn(Fail(L"pre-write guard (logfile state)", state));
				return false;
			}
			log.step(L"logfile state:\n" + state);
			const bool cached = state.find(L"cached_metadata=YES") != std::wstring::npos;
			if (cached)
			{
				log.warn(
					Fail(
						L"pre-write guard (logfile state)",
						L"$LogFile restart page is v2.0 -- Windows holds cached metadata for "
						L"this volume (fast startup / hibernation / power-cut state). "
						L"ntfscp cannot mount it read-write and neither should we write the "
						L"hive while the OS cache can overwrite it. Do a REAL shutdown "
						L"(shutdown /s, not restart) or 'powercfg /h off', then retry"));
				return false;
			}
			return true;
		}

	} // namespace

	// 确保「未签名的 WinDisk 能被装载」：装载 → 被 577 拒绝则 kdu -dse 0 → 重新装载 → 复测。
	// melt 的第一步与环境自检共用这一份实现（环境自检原先只报"melt 会去关它"，那是预测不是结论）。
	//
	// 服务键的清理只发生在"确定没有驱动在跑"时：装载成功就**绝不能删**（驱动还加载着，删键会让
	// SCM 与注册表脱节 —— 实测后果是下一次 ChangeServiceConfigW 报 error 2）。
	DriverLoadOutcome EnsureUnsignedDriverLoads(
		const std::filesystem::path &exeDir,
		bool                         allowKdu)
	{
		DriverLoadOutcome           outcome;
		const std::filesystem::path sysPath = exeDir / kDefaultSysName;
		if (!icemelt::PathIsRegularFile(sysPath))
		{
			outcome.firstError = FormatW(L"driver file not found: %ls", sysPath.c_str());
			return outcome;
		}

		std::wstring error;
		outcome.result = LoadDriver(sysPath, kLoaderServiceName, error);
		if (outcome.result == DriverLoad::Loaded)
		{
			// WinDisk 已经在内核中运行，不能在这里卸载；RunMelt 会在所有 raw 操作完成后
			// 先关闭设备再删除 SCM 服务键。导出的 SYSTEM 副本也会单独剥离该键。
			return outcome;
		}
		outcome.firstError = error;

		// 到这里的两种失败都没有驱动在跑（被拒的装载不会加载任何东西），所以删掉本次探测
		// 建出来的服务键是安全的 —— 不删的话，每次提权探测都会在活动注册表里留一个。
		const auto cleanup = [&]
		{
			icemelt::UnloadDriver(kLoaderServiceName);
		};
		if (outcome.result != DriverLoad::SignatureRejected)
		{
			cleanup(); // 与签名无关的失败（服务注册/权限/文件…）
			return outcome;
		}
		if (!allowKdu)
		{
			cleanup(); // 纯报告路径（--dump）：如实说"被拦"，不去改系统
			return outcome;
		}

		// 577 = 签名强制还在拦，这是唯一的"DSE 没解开"证据。关掉它，再用重新装载来证明真的解开了。
		outcome.kduRan = true;
		{
			// 只要 sink：把 kdu 的原始输出收进 outcome，由调用方决定怎么展示
			const Log collect{
				nullptr,
				[&](const std::wstring &line)
				{
					outcome.kduLog += line + L"\n";
				}
			};
			std::wstring kduError;
			if (!RunKduDseOff(exeDir, collect, kduError))
			{
				outcome.retryError = kduError;
				cleanup();
				return outcome;
			}
		}

		outcome.result = LoadDriver(sysPath, kLoaderServiceName, error);
		if (outcome.result != DriverLoad::Loaded)
		{
			outcome.retryError = error;
			cleanup();
		}
		return outcome;
	}

	MeltResult RunMelt(const MeltOptions &opt, const MeltLogger &log)
	{
		MeltResult                  result;
		const Log                   emit{&result, log};
		const std::filesystem::path exeDir = opt.exeDir.empty() ? ExeDir() : opt.exeDir;
		std::wstring                error;

		emit.step(L"IceMelt melt starting");

		// ---- 1. 预检 ---------------------------------------------------------------
		if (!IsProcessElevated())
		{
			emit.warn(Fail(L"preflight", L"process is not elevated"));
			return result;
		}

		// WinRE/WinPE 里 HKLM\SYSTEM 是**安装环境自己的**注册表，系统卷也不是目标机的系统卷；
		// 在这儿导出再写回，等于把 WinRE 的 hive 装到目标机上（机器直接起不来）。
		// 这一条必须在任何导出动作之前，因为"导出错了对象"之后已经无法挽回。
		if (IsWindowsPreinstallationEnvironment())
		{
			emit.warn(
				Fail(
					L"preflight",
					L"running inside WinPE/WinRE: HKLM\\SYSTEM here is the recovery "
					L"environment's own hive, not the target system's"));
			emit.warn(
				L"    -> run IceMelt from the target Windows installation itself "
				L"(a VM snapshot is the rollback)");
			return result;
		}


		const std::filesystem::path sysPath =
				opt.winDiskSysPath.empty()
					? (exeDir / kDefaultSysName)
					: opt.winDiskSysPath;
		if (!icemelt::PathIsRegularFile(sysPath))
		{
			emit.warn(
				Fail(
					L"WinDisk driver",
					FormatW(L"missing: %ls", sysPath.c_str())));
			return result;
		}
		else
		{
			emit.ok(FormatW(L"WinDisk driver: %ls", sysPath.c_str()));
		}

		// 先运行 KDU，再装载驱动并定位系统卷；KDU 退出码不是 DSE 状态判据。
		WinDiskDevice device;
		VolumeInfo vol;
		emit.warn(L"Running KDU before confirmation may change driver signature enforcement, even if this run later fails");
		if (!RunKduDseOff(exeDir, emit, error))
		{
			emit.warn(Fail(L"run KDU", error));
			return result;
		}
		const DriverLoad load = LoadDriver(sysPath, kLoaderServiceName, error);
		if (load != DriverLoad::Loaded)
		{
			emit.warn(Fail(L"load driver after KDU", error));
			if (load == DriverLoad::SignatureRejected)
				emit.warn(L"driver signature rejection can also be caused by HVCI, WDAC, or a driver blocklist");
			icemelt::UnloadDriver(kLoaderServiceName);
			return result;
		}
		emit.ok(L"driver loaded after KDU");

		if (!device.Open(error))
		{
			emit.warn(Fail(L"open device", error));
			return result;
		}
		emit.ok(FormatW(L"opened device %ls", DeviceSymbolicLink()));

		if (!QueryVolumeInfo(kSystemVolume, vol, error))
		{
			emit.warn(Fail(L"query volume info", error));
			return result;
		}
		emit.ok(
			FormatW(
				L"volume %ls: disk=%u offset=%llu length=%llu (bps=%u spc=%u)",
				kSystemVolume,
				vol.diskNumber,
				vol.volumeOffset,
				vol.volumeLength,
				vol.bytesPerSector,
				vol.sectorsPerCluster));

		if (!device.SetTargetDisk(vol.diskNumber, error))
		{
			emit.warn(Fail(L"CTL_CHANGE_TARGET_DISK", error));
			return result;
		}
		emit.ok(FormatW(L"target disk set to %u", vol.diskNumber));

		// ---- 4. 名单 ---------------------------------------------------------------
		std::vector<std::filesystem::path> searched;
		const auto                         targets = LoadTargets(exeDir, &searched);
		const auto                         names   = TargetNames(targets);
		for (const auto &path: searched)
		{
			emit.step(
				FormatW(
					L"looked for targets file: %ls (%ls)",
					path.c_str(),
					icemelt::PathIsRegularFile(path) ? L"present" : L"absent"));
		}
		emit.ok(FormatW(L"targets loaded: %zu entries", targets.size()));
		for (const auto &t: targets) emit.step(
			FormatW(L"  %ls  (%ls)", t.name.c_str(), t.label.c_str()));

		// 注册表这一步是否真的改动了东西：决定后面中止时要不要点明"已留下半成品状态"。
		bool registryModified = false;

		// 注册表被改过之后，任何中止都必须把这件事讲清楚：改动在**内存里的活动注册表**上，
		// Windows 的懒写回会在几秒内落到磁盘 —— 也就是说下次正常重启时这些过滤器驱动已经
		// 不会加载了，哪怕这次根本没写 hive。不点明的话，"nothing was written to the raw
		// disk" 会让人以为系统回到了原样。
		const auto abortAfterRegistry = [&](const std::wstring &message)
		{
			emit.warn(message);
			if (registryModified)
			{
				emit.warn(
					L"note: the live registry was already modified in this run (filter entries "
					L"rewritten / service keys deleted). Windows flushes those lazily, so the "
					L"next normal reboot already drops these filter drivers even though the "
					L"SYSTEM hive was never rewritten - a partial state, not a no-op.");
			}
			return result;
		};

		// ---- 5. 注册表摘除 ----------------------------------------------------------
		const EditReport filters = StripFilterEntries(names);
		for (const auto &v: filters.changedValues) emit.ok(
			FormatW(L"rewrote filter value: %ls", v.c_str()));
		if (filters.changedValues.empty()) emit.step(
			L"no filter entry matched the target list");

		const EditReport services = DeleteServiceKeys(names);
		for (const auto &k: services.deletedKeys) emit.ok(
			FormatW(L"deleted service key: %ls", k.c_str()));
		for (const auto &k: services.absentKeys) emit.step(
			FormatW(L"service key absent: %ls", k.c_str()));
		if (services.deletedKeys.empty()) emit.step(
			L"no target service key existed in the registry");

		for (const auto &f: filters.failures) emit.warn(Fail(L"filter value", f));
		for (const auto &f: services.failures) emit.warn(Fail(L"service key", f));
		registryModified = !filters.changedValues.empty() || !services.deletedKeys.empty();
		if (!filters.failures.empty() || !services.failures.empty())
		{
			return abortAfterRegistry(
				L"registry stripping failed; aborting before any raw disk write");
		}

		// ---- 6. 导出 hive ----------------------------------------------------------
		const std::filesystem::path hivePath =
				opt.hiveOutPath.empty() ? DefaultHivePath() : opt.hiveOutPath;
		if (!ExportSystemHive(hivePath, error))
		{
			return abortAfterRegistry(Fail(L"export SYSTEM hive", error));
		}
		emit.ok(FormatW(L"exported SYSTEM hive to %ls", hivePath.c_str()));

		// 把**装载用的服务键**从这份副本里摘掉（见 hive.h::RemoveServiceFromExportedHive）。
		// 这是"改副本，不改活动注册表"：活动注册表那一侧归 SCM 管（CreateServiceW /
		// ChangeServiceConfigW），我们只在写回目标机的那份 hive 里删掉它 —— 否则目标系统会永久
		// 留下一个 ImagePath 指向本机 exe 目录的 WinDisk 服务。
		std::wstring stripError;
		if (RemoveServiceFromExportedHive(hivePath, kLoaderServiceName, stripError))
		{
			emit.ok(
				FormatW(
					L"removed the transient service key '%ls' from the exported hive",
					kLoaderServiceName));
		}
		else
		{
			return abortAfterRegistry(
				Fail(
					L"remove the loader's own service key from the exported hive",
					stripError));
		}

		// ---- 7. 用户确认（此前尚未发生任何裸盘写入）--------------------------------
		result.pending.push_back(L"KDU -dse 0 was already run before this confirmation; it may have changed driver signature enforcement");
		result.pending.push_back(
			FormatW(
				L"already removed the loader's transient service key '%ls' from the exported hive "
				L"before writing it back",
				kLoaderServiceName));
		result.pending.push_back(
			FormatW(
				L"copy %ls to %ls on the raw disk (the volume's real name for it is resolved first, "
				L"so a case difference cannot make ntfscp create a second file)",
				hivePath.c_str(),
				kNtfsSystemHive));
		if (icemelt::PathIsRegularFile(kHiveBackupWin32))
		{
			result.pending.push_back(
				FormatW(
					L"copy the same hive to %ls as well (the write will not be verified)",
					kHiveBackupWin32));
		}
		// 提醒操作者 RegBack 也会被覆盖。
		if (icemelt::PathIsRegularFile(kHiveBackupWin32))
			result.pending.push_back(L"RegBack will be overwritten too; take a VM snapshot before continuing if needed");
		// 最后一条不是"工具要执行的动作"，而是交回给人的那一步：本版不代替人重启，也没有任何
		// 会 bugcheck 这台机器的路径。列在这里是因为它同样是"接下来会发生什么"的一部分 ——
		// 确认框只显示这份清单。
		result.pending.push_back(
			L"hand the reboot back to you: nothing is reset automatically; writes will not be read back or verified");

		if (!opt.confirm)
		{
			return abortAfterRegistry(
				L"no confirmation callback provided; refusing to write the raw disk");
		}
		emit.warn(L"Raw hive writes cannot be rolled back by this tool; take a VM snapshot before continuing if needed");
		for (const auto &item: result.pending) emit.warn(L"pending: " + item);
		if (!opt.confirm(result))
		{
			return abortAfterRegistry(
				L"confirmation declined; nothing was written to the raw disk");
		}

		// ---- 8. 解析卷上真实名称并写回 hive -----------------------------------------
		//
		// 为什么必须这么做：NTFS 大小写不敏感是靠 $UpCase 表实现的，该表不可用（或卷被改坏过）时
		// ntfs-3g 的查找会退化成精确大小写匹配 —— 大写 `SYSTEM` 查不到、而真实名字是小写
		// `system`。更危险的是 **ntfscp 在目标查不到时会 ntfs_new_file 新建一个**：那样就会在
		// 同目录里写出一个大小写不同的重名文件，真正的 hive 反而一个字节都没改。
		std::wstring ntfsHivePath = kNtfsSystemHive;
		{
			std::wstring canonical;
			bool         ambiguous = false;
			if (NtfsResolvePath(
				device.raw(),
				vol,
				kNtfsSystemHive,
				canonical,
				&ambiguous))
			{
				if (ambiguous)
				{
					// 目录里已经有"只有大小写不同"的重名文件。NTFS 按设计不允许这种状态，说明
					// 这个卷已经被写坏过（极可能就是 ntfscp 在大小写不匹配时 ntfs_new_file 造的）。
					// 此时再写哪一份都是错的：往里写可能正好覆盖引导器要用的那份。
					return abortAfterRegistry(FormatW(
						L"multiple hive names differ only by case (resolved name %ls); refusing to write",
						canonical.c_str()));
				}
				if (canonical != kNtfsSystemHive)
				{
					emit.warn(
						FormatW(
							L"the hive's name on this volume is %ls, not %ls; using the real name "
							L"for the write",
							canonical.c_str(),
							kNtfsSystemHive));
				}
				else
				{
					emit.step(
						FormatW(
							L"target name confirmed on the volume: %ls",
							canonical.c_str()));
				}
				ntfsHivePath = canonical;
			}
			else
			{
				emit.warn(L"could not resolve the hive's real name on this volume; using the literal path without verifying the target");
			}
		}

		// $LogFile 状态守卫保留；它只读，不会修改卷。
		if (!LogfileStateGuard(device, vol, emit))
		{
			return abortAfterRegistry(L"aborting before any raw disk write: the volume's $LogFile indicates cached metadata or could not be inspected");
		}

		const auto writeHive = [&](const std::wstring &dest) -> bool
		{
			int exitCode = -1;
			std::wstring output;
			std::wstring writeError;
			// 即便工具失败，也可能已经对卷做了部分写入。
			result.wroteDisk = true;
			if (!NtfsCopyIn(device.raw(), vol, hivePath, dest, exitCode, output, writeError))
			{
				emit.warn(Fail(FormatW(L"ntfscp %ls", dest.c_str()), writeError));
				if (!output.empty()) emit.warn(output);
				return false;
			}
			if (!output.empty()) emit.step(L"ntfscp output:\n" + output);
			if (exitCode != 0 || output.find(L"ERROR") != std::wstring::npos)
			{
				emit.warn(FormatW(L"ntfscp %ls exited with %d; the target may be partially written", dest.c_str(), exitCode));
				return false;
			}
			return true;
		};

		if (!writeHive(ntfsHivePath))
		{
			emit.warn(L"SYSTEM write failed; the disk may be partially modified. Do not assume the hive is intact.");
			return result;
		}
		emit.ok(L"SYSTEM write reported success; contents were not read back");

		if (icemelt::PathIsRegularFile(kHiveBackupWin32))
		{
			if (!writeHive(kNtfsHiveBackup))
			{
				emit.warn(L"RegBack write failed after the SYSTEM write; either target may require recovery");
				return result;
			}
			emit.ok(L"RegBack SYSTEM write reported success; contents were not read back");
		}
		else
		{
			emit.step(L"no config\\RegBack\\SYSTEM on this system; skipping it");
		}

		// ---- 10. 收尾：卸载驱动，把重启交回给操作者 ---------------------------------
		//

		// 所有 raw I/O 已完成；现在才关闭设备并卸载 WinDisk。这样活动 SYSTEM 不会留下
		// Services\\WinDisk，也不会在下次启动触发“Windows 要求已数字签名的驱动程序”提示。
		device.Close();
		if (UnloadDriver(kLoaderServiceName))
		{
			emit.ok(L"unloaded WinDisk and removed its transient service entry");
		}
		else
		{
			emit.warn(
				L"could not unload/remove WinDisk service entry; do not reboot if the live "
				L"registry still contains Services\\WinDisk");
			return result;
		}

		emit.ok(L"all requested writes reported success; they were not read back or verified");
		emit.warn(L"nothing is reset automatically; restart the machine yourself when ready");
		result.ok = true;
		return result;
	}

} // namespace icemelt
