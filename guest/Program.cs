using System;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Windows.Forms;

namespace Win10Bridge
{
    internal static class Program
    {
        [STAThread]
        private static void Main()
        {
            try
            {
                TouchInjector.Initialize();
                using (var agent = new GuestAgent())
                using (var clipboard = new ClipboardSync(agent.SendClipboard))
                {
                    agent.ClipboardReceived += clipboard.ApplyFromHost;
                    agent.Start();
                    Application.Run();
                }
            }
            catch (System.ComponentModel.Win32Exception error)
            {
                Trace.TraceError("Guest touch agent stopped: " + error);
                Environment.ExitCode = 1;
            }
            catch (IOException error)
            {
                Trace.TraceError("Guest touch agent stopped: " + error);
                Environment.ExitCode = 1;
            }
            catch (UnauthorizedAccessException error)
            {
                Trace.TraceError("Guest touch agent stopped: " + error);
                Environment.ExitCode = 1;
            }
            catch (ExternalException error)
            {
                Trace.TraceError("Guest touch agent stopped: " + error);
                Environment.ExitCode = 1;
            }
            catch (DllNotFoundException error)
            {
                Trace.TraceError("Guest touch agent stopped: " + error);
                Environment.ExitCode = 1;
            }
            catch (EntryPointNotFoundException error)
            {
                Trace.TraceError("Guest touch agent stopped: " + error);
                Environment.ExitCode = 1;
            }
            catch (ArgumentException error)
            {
                Trace.TraceError("Guest touch agent stopped: " + error);
                Environment.ExitCode = 1;
            }
        }
    }
}
