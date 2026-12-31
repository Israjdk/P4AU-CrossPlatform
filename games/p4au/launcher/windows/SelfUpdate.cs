using System.Diagnostics;
using System.Globalization;
using System.Net.Http;
using System.Text;
using System.Text.Json;

namespace P4AuLauncher;

public static class SelfUpdate
{
    public const string CurrentVersion = "1.3.4";
    private const string LatestApi = "https://api.github.com/repos/Israjdk/P4AU-CrossPlatform/releases/latest";
    private static readonly SemaphoreSlim CheckLock = new(1, 1);

    public static int[] ParseVersion(string value)
    {
        var text = (value ?? "").Trim().TrimStart('v', 'V');
        int dash = text.IndexOf('-');
        if (dash >= 0) text = text[..dash];
        var parts = text.Split('.');
        var outv = new int[4];
        for (int i = 0; i < Math.Min(parts.Length, 4); i++)
            int.TryParse(parts[i], NumberStyles.Integer, CultureInfo.InvariantCulture, out outv[i]);
        return outv;
    }

    public static bool IsNewerVersion(string latest, string current)
    {
        var a = ParseVersion(latest);
        var b = ParseVersion(current);
        for (int i = 0; i < 4; i++)
            if (a[i] != b[i]) return a[i] > b[i];
        return false;
    }

    public static async Task<(string tag, string name, string url)?> CheckLatestAsync()
    {
        try
        {
            using var http = new HttpClient { Timeout = TimeSpan.FromSeconds(8) };
            http.DefaultRequestHeaders.UserAgent.ParseAdd("P4AU-Launcher/" + CurrentVersion);
            http.DefaultRequestHeaders.Accept.ParseAdd("application/vnd.github+json");
            string raw = await http.GetStringAsync(LatestApi);
            using var doc = JsonDocument.Parse(raw);
            var root = doc.RootElement;
            string tag = root.TryGetProperty("tag_name", out var t) ? (t.GetString() ?? "") : "";
            if (string.IsNullOrWhiteSpace(tag) || !IsNewerVersion(tag, CurrentVersion)) return null;
            if (!root.TryGetProperty("assets", out var assets) || assets.ValueKind != JsonValueKind.Array) return null;
            foreach (var asset in assets.EnumerateArray())
            {
                string name = asset.TryGetProperty("name", out var n) ? (n.GetString() ?? "") : "";
                string url = asset.TryGetProperty("browser_download_url", out var u) ? (u.GetString() ?? "") : "";
                string low = name.ToLowerInvariant();
                if (string.IsNullOrWhiteSpace(url)) continue;
                if (low.StartsWith("p4au-windows") && low.EndsWith(".zip"))
                    return (tag, name, url);
            }
            foreach (var asset in assets.EnumerateArray())
            {
                string name = asset.TryGetProperty("name", out var n) ? (n.GetString() ?? "") : "";
                string url = asset.TryGetProperty("browser_download_url", out var u) ? (u.GetString() ?? "") : "";
                string low = name.ToLowerInvariant();
                if (!string.IsNullOrWhiteSpace(url) && low.Contains("windows") && low.EndsWith(".zip"))
                    return (tag, name, url);
            }
        }
        catch
        {
            // Offline or GitHub unavailable: startup continues normally.
        }
        return null;
    }

    public static async Task DownloadAsync(string url, string path)
    {
        Directory.CreateDirectory(Path.GetDirectoryName(path)!);
        using var http = new HttpClient { Timeout = TimeSpan.FromMinutes(10) };
        http.DefaultRequestHeaders.UserAgent.ParseAdd("P4AU-Launcher/" + CurrentVersion);
        using var resp = await http.GetAsync(url, HttpCompletionOption.ResponseHeadersRead);
        resp.EnsureSuccessStatusCode();
        await using var input = await resp.Content.ReadAsStreamAsync();
        await using var output = File.Create(path);
        await input.CopyToAsync(output, 1024 * 1024);
    }

    private static string PsQuote(string value) => "'" + (value ?? "").Replace("'", "''") + "'";

    public static void LaunchUpdater(AppPaths paths, string zipPath)
    {
        string exe = Environment.ProcessPath;
        if (string.IsNullOrWhiteSpace(exe)) exe = Path.Combine(paths.Root, "P4AU-Launcher.exe");
        string script = Path.Combine(Path.GetTempPath(), "p4au-self-update.ps1");
        string body =
            "$ErrorActionPreference = 'Stop'\r\n" +
            $"Wait-Process -Id {Environment.ProcessId} -Timeout 60 -ErrorAction SilentlyContinue\r\n" +
            "Start-Sleep -Milliseconds 600\r\n" +
            "$ok = $false\r\n" +
            "for ($i = 0; $i -lt 12 -and -not $ok; $i++) {\r\n" +
            "  try {\r\n" +
            $"    Expand-Archive -LiteralPath {PsQuote(zipPath)} -DestinationPath {PsQuote(paths.Root)} -Force\r\n" +
            "    $ok = $true\r\n" +
            "  } catch {\r\n" +
            "    Start-Sleep -Milliseconds 750\r\n" +
            "  }\r\n" +
            "}\r\n" +
            "if (-not $ok) { exit 1 }\r\n" +
            $"Start-Process -FilePath {PsQuote(exe)} -WorkingDirectory {PsQuote(paths.Root)}\r\n";
        File.WriteAllText(script, body, new UTF8Encoding(false));
        var psi = new ProcessStartInfo
        {
            FileName = "powershell.exe",
            Arguments = $"-NoProfile -ExecutionPolicy Bypass -File \"{script}\"",
            UseShellExecute = false,
            CreateNoWindow = true,
            WindowStyle = ProcessWindowStyle.Hidden,
        };
        Process.Start(psi);
    }

    public static async Task CheckAndPromptAsync(MainForm owner, AppPaths paths, Action<string, Color> setStatus,
        bool manual = false)
    {
        if (!await CheckLock.WaitAsync(0)) return;
        try
        {
            if (manual) setStatus("Buscando actualización en GitHub...", Theme.Dim);
            var rel = await CheckLatestAsync();
            if (rel == null)
            {
                setStatus("", Theme.Dim);
                if (manual)
                    Dialogs.Info(owner, "Actualización",
                        $"No hay actualizaciones disponibles o no se pudo consultar GitHub.\nVersión actual: {CurrentVersion}.",
                        false);
                return;
            }
            string tag = rel.Value.tag;
            setStatus("", Theme.Dim);
            bool go = Dialogs.Confirm(owner, "Actualización disponible",
                $"Hay una nueva versión de P4AU ({tag}).\nActualmente tienes {CurrentVersion}.\n\n" +
                "¿Descargar e instalar la actualización ahora? El launcher se reiniciará al terminar.");
            if (!go) return;
            try
            {
                setStatus($"Descargando actualización {tag}...", Theme.Dim);
                string dir = Path.Combine(Path.GetTempPath(), "P4AU-update");
                string zip = Path.Combine(dir, rel.Value.name);
                await DownloadAsync(rel.Value.url, zip);
                setStatus($"Instalando actualización {tag}...", Theme.Dim);
                LaunchUpdater(paths, zip);
                Application.Exit();
            }
            catch (Exception e)
            {
                setStatus("No se pudo actualizar: " + e.Message, Theme.Red);
                Dialogs.Info(owner, "Actualización", "No se pudo descargar la actualización:\n" + e.Message, true);
            }
        }
        finally
        {
            CheckLock.Release();
        }
    }
}
