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
                ConfigureTrace();
                Trace.TraceInformation("Guest agent starting in session "
                                       + Process.GetCurrentProcess().SessionId);
                var agent = new GuestAgent();
                try
                {
                    using (var clipboard = new ClipboardSync(agent.SendClipboard))
                    {
                        agent.ClipboardReceived += clipboard.ApplyFromHost;
                        agent.Connected += clipboard.OnTransportConnected;
                        agent.Disconnected += clipboard.OnTransportDisconnected;
                        try
                        {
                            agent.Start();
                            Application.Run();
                        }
                        finally
                        {
                            agent.ClipboardReceived -= clipboard.ApplyFromHost;
                            agent.Connected -= clipboard.OnTransportConnected;
                            agent.Disconnected -= clipboard.OnTransportDisconnected;
                            agent.Dispose();
                        }
                    }
                }
                finally
                {
                    agent.Dispose();
                }
            }
            catch (System.ComponentModel.Win32Exception error)
            {
                Trace.TraceError("Guest clipboard agent stopped: " + error);
                Environment.ExitCode = 1;
            }
            catch (IOException error)
            {
                Trace.TraceError("Guest clipboard agent stopped: " + error);
                Environment.ExitCode = 1;
            }
            catch (UnauthorizedAccessException error)
            {
                Trace.TraceError("Guest clipboard agent stopped: " + error);
                Environment.ExitCode = 1;
            }
            catch (ExternalException error)
            {
                Trace.TraceError("Guest clipboard agent stopped: " + error);
                Environment.ExitCode = 1;
            }
            catch (DllNotFoundException error)
            {
                Trace.TraceError("Guest clipboard agent stopped: " + error);
                Environment.ExitCode = 1;
            }
            catch (EntryPointNotFoundException error)
            {
                Trace.TraceError("Guest clipboard agent stopped: " + error);
                Environment.ExitCode = 1;
            }
            catch (ArgumentException error)
            {
                Trace.TraceError("Guest clipboard agent stopped: " + error);
                Environment.ExitCode = 1;
            }
            finally
            {
                Trace.Flush();
            }
        }

        private static void ConfigureTrace()
        {
            string localAppData = Environment.GetFolderPath(
                Environment.SpecialFolder.LocalApplicationData);
            if (String.IsNullOrEmpty(localAppData))
            {
                throw new IOException("The local application data path is unavailable");
            }

            string logDirectory = Path.Combine(localAppData, "VirtViewerQt");
            Directory.CreateDirectory(logDirectory);
            string logPath = Path.Combine(logDirectory, "win10-bridge-agent.log");
            Trace.Listeners.Add(new TextWriterTraceListener(logPath));
            Trace.AutoFlush = true;
            Trace.TraceInformation("Writing diagnostics to " + logPath);
        }
    }
}
