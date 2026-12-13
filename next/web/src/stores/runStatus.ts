import type { RunState } from "../api/types";
// 引擎终态不是“设备已经释放”。Failed + quiescent=false 必须继续保持忙碌和停止入口。
export function runBusy(run?: RunState): boolean {
  if (!run) return false;
  return run.busy === true || run.repeat?.active === true || run.submission?.state === "preparing" ||
    ["Preparing", "Running", "Recovering", "StopRequested"].includes(run.state ?? "") ||
    (run.quiescent === false && Boolean(run.run_id));
}
const runErrors: Record<string, string> = {
  RUN_REOBSERVATION_REQUIRED: "未确认安全页面，请确认原设备停在城镇、迷宫主界面或标题页后再启动",
  RUN_PREVIOUS_DELIVERY_UNKNOWN: "上次输入送达状态未知，请先核对游戏现场",
  RUN_PREVIOUS_EFFECT_UNSETTLED: "上次业务结果未结清，请先核对回执",
  RUN_PREVIOUS_INPUT_PROTECTED: "上次操作需要人工确认，已阻止启动",
  RUN_PREVIOUS_RECEIPT_INVALID: "上次运行回执不完整或不一致，已阻止启动",
  RUN_PREVIOUS_REVISION_MISMATCH: "上次失败的运行版本不匹配，已阻止启动",
  NAVIGATION_PAGE_UNCONFIRMED: "导航未确认到达，已停止并保留输入回执",
};
export function runErrorLabel(error: string): string {
  const code = error.split(":")[0];
  return runErrors[code] ?? code;
}
export function displayRunState(run?: RunState): string {
  if (run?.repeat?.state === "stopping") return "正在停止循环";
  if (run?.repeat?.active && run.repeat.state === "waiting") return "等待下一轮";
  if (run?.repeat?.active && run.repeat.state === "starting") return "正在启动下一轮";
  if (run?.submission?.state === "preparing") return "正在准备启动";
  if (run?.submission?.state === "cancelled" && !runBusy(run)) return "启动准备已取消";
  if (run?.submission?.state === "failed" && !runBusy(run)) return "启动失败";
  if (run?.repeat?.state === "failed") return "循环已因异常停止";
  if (run?.quiescent === false && run.state === "Failed") return "失败，仍在清理（设备未释放）";
  return run?.state ?? "Idle";
}
