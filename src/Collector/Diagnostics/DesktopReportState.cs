namespace MentorRecorder.Collector.Diagnostics;

/// <summary>Graphics API the Desktop's main window renders with (Qt's scene graph backend).</summary>
/// <remarks>
/// The members are spelled for their wire tokens (<see cref="Domain.EnumWire{TEnum}"/>): <c>Direct3d11</c>
/// is <c>DIRECT3D11</c>, whereas <c>Direct3D11</c> would be <c>DIRECT3_D11</c> and <c>OpenGL</c> would be
/// <c>OPEN_GL</c>. ContractRequestSampleTests pins them to contracts/ipc-v1.schema.json.
/// </remarks>
public enum DesktopGraphicsApi
{
    /// <summary>The Desktop could not tell.</summary>
    Unknown,

    /// <summary>Direct3D 11, Qt's default on Windows.</summary>
    Direct3d11,

    /// <summary>Direct3D 12.</summary>
    Direct3d12,

    /// <summary>OpenGL.</summary>
    Opengl,

    /// <summary>Vulkan.</summary>
    Vulkan,

    /// <summary>Qt's software renderer: nothing is drawn through the graphics card.</summary>
    Software,

    /// <summary>Any other backend.</summary>
    Other,
}

/// <summary>
/// Maker of the adapter the Desktop renders on, from its PCI vendor id. Microsoft is the WARP
/// software adapter (Microsoft Basic Render Driver). Unknown when the graphics API reports no id
/// (OpenGL does not) or nothing renders through an adapter at all.
/// </summary>
public enum DesktopGpuVendor
{
    /// <summary>No vendor id was reported.</summary>
    Unknown,

    /// <summary>NVIDIA, vendor id 0x10DE.</summary>
    Nvidia,

    /// <summary>AMD, vendor id 0x1002.</summary>
    Amd,

    /// <summary>Intel, vendor id 0x8086.</summary>
    Intel,

    /// <summary>Microsoft, vendor id 0x1414: the WARP software adapter.</summary>
    Microsoft,

    /// <summary>Any other vendor id.</summary>
    Other,
}

/// <summary>Which of its two forms the 统计浮窗 takes (docs/ui-design.md §4.9).</summary>
public enum FloatingWindowForm
{
    /// <summary>The full window with its modules.</summary>
    Full,

    /// <summary>The one-line mini bar.</summary>
    Mini,
}

/// <summary>The 统计浮窗 when the report was asked for.</summary>
/// <param name="Visible">Open: a topmost window over the game, animated while a duty is recorded. Not remembered across launches.</param>
/// <param name="Form">Full window or mini bar; remembered in the settings, so it is the form it would open in.</param>
/// <param name="Locked">Click-through (锁定), so it takes no mouse input.</param>
public sealed record FloatingWindowState(bool Visible, FloatingWindowForm Form, bool Locked);

/// <summary>
/// What the Desktop says about itself in an <c>ExportDiagnosticsReport</c> request: how it draws
/// and whether the 统计浮窗 sits over the game (issue #69, docs/capture-diagnostics.md §9). Only
/// declared tokens and flags, so the report's whitelist holds without filtering anything. It is
/// the state at the moment of the export: whether the window was open in an earlier session does
/// not survive a restart.
/// </summary>
/// <param name="GraphicsApi">Graphics API of the main window.</param>
/// <param name="GpuVendor">Maker of the adapter it renders on.</param>
/// <param name="Animations">
/// Whether interface animations run: Windows 显示动画 as it was when the report was asked for.
/// </param>
/// <param name="FloatingWindow">The 统计浮窗.</param>
public sealed record DesktopReportState(
    DesktopGraphicsApi GraphicsApi,
    DesktopGpuVendor GpuVendor,
    bool Animations,
    FloatingWindowState FloatingWindow);
