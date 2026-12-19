# Run in Windows PowerShell. Collect only messages delivered to this window.
if (-not ('WheelReceiver' -as [type])) {
    Add-Type -ReferencedAssemblies System.Windows.Forms,System.Drawing -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Windows.Forms;

public sealed class WheelReceiver : Form {
    private readonly Stopwatch clock = Stopwatch.StartNew();
    public readonly List<string> Samples = new List<string>();

    protected override void WndProc(ref Message message) {
        const int WM_MOUSEWHEEL = 0x020A;
        const int WM_MOUSEHWHEEL = 0x020E;
        if (message.Msg == WM_MOUSEWHEEL || message.Msg == WM_MOUSEHWHEEL) {
            long us = clock.ElapsedTicks * 1000000L / Stopwatch.Frequency;
            short delta = unchecked((short)(message.WParam.ToInt64() >> 16));
            string axis = message.Msg == WM_MOUSEWHEEL ? "vertical" : "horizontal";
            Samples.Add(us + "," + axis + "," + delta);
            message.Result = IntPtr.Zero;
            return;
        }
        base.WndProc(ref message);
    }
}
'@
}
$window = New-Object WheelReceiver
$window.Text = 'Wheel probe'
try {
    [void]$window.ShowDialog()
    'guest_us,axis,delta'
    $window.Samples
} finally {
    $window.Dispose()
}
