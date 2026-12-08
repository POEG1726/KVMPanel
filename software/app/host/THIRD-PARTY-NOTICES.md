# 第三方声明

## Fantec

KVMPanel.App 的界面样式和部分辅助代码改编自 Fantec（本地源码 `D:\MyProj\Fantec`）。
改编过的文件顶部都有一行：

```
// Adapted from Fantec (MIT License, Copyright (c) 2026 Fantec contributors).
```

改编文件（相对 `src/KVMPanel.App/`）：

- `KVMPanel.App.csproj`、`app.manifest`
- `App.xaml`、`App.xaml.cs`
- `MainWindow.xaml`、`MainWindow.xaml.cs`
- `Services/Look.cs`、`Services/Theming.cs`、`Services/Motion.cs`、`Services/Wheel.cs`
- `Services/HostClient.cs`、`Services/Session.cs`
- `Controls/FormRow.cs`、`Controls/CardGrid.cs`
- `Views/Dialogs.cs`、`Views/PageView.cs`、`Views/AboutView.cs`

后台的改编文件（相对 `src/`）：

- `KVMPanel.Host/Native.cs`（Fantec.Tray/Native.cs）
- `KVMPanel.Host/Tray.cs`（Fantec.Tray/Program.cs 的托盘部分）
- `KVMPanel.Host.Core/Pipe/PipeServer.cs`（Fantec.Service/ServiceHost.cs 的管道部分）

许可证原文：

```
MIT License

Copyright (c) 2026 Fantec contributors

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```
