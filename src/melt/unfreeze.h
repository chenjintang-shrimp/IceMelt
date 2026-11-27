// IceMelt —— “解冻”编排
//
// 顺序（每步失败即中止，保留已完成步骤的日志）：
//   1 预检：提权 / WinDisk 驱动就位
//   2 运行 kdu -dse 0，再装载 WinDisk
//   3 卷信息 + 切换目标磁盘
//   4 加载名单
//   5 注册表摘除
//   6 导出 hive，从副本离线摘掉装载用的服务键
//   7 用户确认（此前尚未发生任何裸盘写入；KDU 和活动注册表已修改）
//   8 解析目标名称，检查 $LogFile 状态，写回 SYSTEM 和已有的 RegBack 副本
//   9 卸载驱动，将重启交给操作者；写入不做读回验证
//
// **本工具不做任何自动复位**：改动是在基线（裸盘）上的，按一次普通重启就能生效，所以
// 重启这一步交回给人 —— 他能先读完日志、再用别的工具核对现场。没有任何路径会去 bugcheck
// 这台机器（早期版本在这里读一次回车就 KeBugCheckEx，已移除：它存在的理由是"防止内存里的
// 注册表刷回磁盘覆盖我们写的 hive"，而那个理由在冻结的机器上不成立）。
//
// 确认回调为空时中止，拒绝在没有确认的情况下落盘。

#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "raw/win_disk.h"  // DriverLoad

namespace icemelt
{
	// 装载 WinDisk 时注册的临时服务名。所有写出去/部署出去的 SYSTEM hive（melt 的写回副本、
	// --deploy-esp 的 payload）都必须把它摘掉 —— 否则目标系统会永久留下一个 ImagePath
	// 指向本机 exe 目录的服务。
	inline constexpr const wchar_t *kLoaderServiceName = L"WinDisk";

	// 「未签名的 WinDisk 能不能装载」这一次探测的完整结果。
	//
	// 判据只有一个 —— 装载返回码（见 win_disk.h::DriverLoad）：577 就是签名强制还在拦。
	// 被拦下时**不是**去换个接口"查 DSE"，而是直接 kdu -dse 0，然后**重新装载一次**：
	// 装上了才算真的解开。kdu 自己的退出码不作数（它的 ControlDSE 回调在"值本来就是 0"时
	// 也返回 1，实测）。
	struct DriverLoadOutcome
	{
		DriverLoad   result = DriverLoad::Failed; // 最终的装载结果
		bool         kduRan = false;              // 这次是否真的调用过 kdu
		std::wstring firstError;                  // 第一次装载失败的原因（空 = 没失败）
		std::wstring kduLog;                      // kdu 的原始输出（空 = 没调用）
		std::wstring retryError;                  // 重新装载失败的原因（空 = 没失败或已成功）
	};

	// 确保「未签名的 WinDisk 能被装载」这件事成立：
	//   装载 → 被 577(ERROR_INVALID_IMAGE_HASH) 拒绝 → kdu -dse 0 → 重新装载 → 复测结果。
	//
	// 环境自检可使用此探测；MELT 自行先运行 KDU，再装载驱动。
	//
	// allowKdu=false：只探测、不调用 kdu（用于 --dump 这类必须保持"只读"的纯报告路径）。
	// 探测失败时会顺手删掉本次探测建出来的服务键 —— 前提正是"装载被拒"，没有驱动在跑，
	// 注册表与 SCM 因此一致；反过来装载成功时**绝不能删**（驱动还加载着，删键会让两者脱节）。
	DriverLoadOutcome EnsureUnsignedDriverLoads(
		const std::filesystem::path &exeDir,
		bool                         allowKdu);

	struct MeltOptions
	{
		std::filesystem::path winDiskSysPath; // 缺省 <exeDir>/WinDisk_x64.sys
		std::filesystem::path hiveOutPath; // 缺省 %TEMP%\icemelt-system.hive
		std::filesystem::path exeDir; // 缺省 ExeDir()
		// 必需：收到「待确认」清单后返回是否继续。为空即中止。
		std::function<bool(const struct MeltResult &)> confirm;
	};

	struct MeltResult
	{
		bool                      ok        = false;
		// 是否已经动过裸盘。失败时调用方据此区分「什么都没发生」与「状态可能不一致」——
		// 这两种情况给用户的指示完全不同。
		bool                      wroteDisk = false;
		std::vector<std::wstring> log;     // 全量日志（ASCII）
		std::vector<std::wstring> pending; // 待用户确认的写入及已发生的副作用
	};

	using MeltLogger = std::function<void(const std::wstring &)>;

	// 执行整条链路。log 可为空；只读阶段（第 6 步）不需要提权以外的条件。
	MeltResult RunMelt(const MeltOptions &opt, const MeltLogger &log);
} // namespace icemelt
