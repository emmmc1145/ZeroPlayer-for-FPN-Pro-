# ESP32-S31 固件工作约定

每次修改固件代码或配置后，自动执行 `powershell -NoProfile -ExecutionPolicy Bypass -File .\flash-com14.ps1`。先编译成功，再烧录 COM14（460800，app-flash，不擦除用户数据）。检查烧录校验及启动日志；失败时说明原因，不要改用其他端口。交付前关闭临时自测。用户在当前任务中另有指示时以该指示为准。
