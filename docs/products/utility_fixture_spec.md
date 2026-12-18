# WineVerity Win32 Utility Fixture 产品规格说明
版本: 1.0.0

## 适用范围
- 产品：WineVerity Win32 Utility Fixture
- 入口：utility_fixture / wv-pilot-util
- 架构：i386 / amd64

### [P0] 主窗口客户区渲染完整非白屏
- 适用版本: 1.0.*
- 前置: APP_BUSINESS_READY
- 操作: 启动主窗口并截取客户区帧画面
- 预期: 截图非空且非纯白/纯黑，包含有效客户区控件
- 禁止: 渲染检查期间禁止发送破坏性关闭指令

### [P1] File 菜单 Alt+F 打开、Escape 关闭及焦点与响应恢复
- 适用版本: 1.0.*
- 前置: APP_BUSINESS_READY, STANDARD_FILE_MENU
- 操作: 校验初始菜单关闭、发送 Alt+F、核对 File 菜单词边界语义项、发送 Escape、校验关闭及窗口响应
- 预期: 弹出锚定于主窗口的 File 菜单并包含 Status/Exit（拒绝 Profile/Renew 误匹配），Escape 后菜单完全消失且主窗口恢复响应
- 禁止: 菜单测试期间禁止触发 Exit 菜单项

### [P0] 获准安全按钮限时高频压测与停压恢复
- 适用版本: 1.0.*
- 前置: APP_BUSINESS_READY
- 操作: 探针识别安全按钮（支持双按钮顺序重定位）、按约定频率和计划次数受控派发点击、冷却 5 秒后校验进程存活与窗口响应
- 预期: 实际派发量满足最低负载门槛且不超计划上限、每个目标均达到约定负载、进程无崩溃、窗口在冷却后恢复响应
- 禁止: 禁止点击破坏性或敏感控件、禁止零负载判通过
