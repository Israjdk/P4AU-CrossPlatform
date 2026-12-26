namespace P4AuLauncher;

internal static class Program
{
    [STAThread]
    private static void Main()
    {
        try
        {
            ApplicationConfiguration.Initialize();
            Application.SetUnhandledExceptionMode(UnhandledExceptionMode.CatchException);
            Application.ThreadException += (_, e) => ShowFatal(e.Exception);
            var paths = PathResolver.Resolve();
            if (paths == null) return;
            Application.Run(new MainForm(paths));
        }
        catch (Exception ex)
        {
            ShowFatal(ex);
        }
    }

    private static void ShowFatal(Exception ex)
    {
        try
        {
            MessageBox.Show("Error inesperado del launcher:\n\n" + ex.Message + "\n\n" + ex.StackTrace,
                "P4AU Launcher", MessageBoxButtons.OK, MessageBoxIcon.Error);
        }
        catch
        {
            // nothing else to do
        }
    }
}
