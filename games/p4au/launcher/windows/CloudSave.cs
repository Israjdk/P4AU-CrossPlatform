using System.IO.Compression;
using System.Net.Http;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace P4AuLauncher;

public sealed class CloudSaveState
{
    public string LocalSha { get; set; } = "";
    public string ServerSha { get; set; } = "";
}

public static class CloudSave
{
    private static readonly HttpClient Http = CreateHttp();

    private static HttpClient CreateHttp()
    {
        var handler = new SocketsHttpHandler
        {
            UseProxy = false,
            ConnectTimeout = TimeSpan.FromSeconds(4),
        };
        return new HttpClient(handler) { Timeout = TimeSpan.FromSeconds(20) };
    }

    private static string SaveFolder(AppPaths paths, LauncherConfig cfg)
    {
        var records = UserInfo.ReadRecords(paths);
        if (records.Count == 0) return "save";
        int idx = ((cfg.UserIndex % records.Count) + records.Count) % records.Count;
        var rec = records[idx];
        return (rec.Hi == UserInfo.UserUidHi && rec.Lo == 1) ? "save" : "save_" + rec.UidHex;
    }

    private static string HashDirectory(string dir)
    {
        if (!Directory.Exists(dir)) return "";
        try
        {
            var files = Directory.GetFiles(dir, "*", SearchOption.AllDirectories)
                .Select(p => (full: p, rel: Path.GetRelativePath(dir, p).Replace('\\', '/')))
                .OrderBy(x => x.rel, StringComparer.Ordinal)
                .ToList();
            if (files.Count == 0) return "";
            using var sha = SHA256.Create();
            using var ms = new MemoryStream();
            foreach (var f in files)
            {
                var rel = Encoding.UTF8.GetBytes(f.rel);
                var data = File.ReadAllBytes(f.full);
                ms.Write(rel);
                ms.WriteByte(0);
                ms.Write(BitConverter.GetBytes((long)data.Length));
                ms.Write(data);
            }
            return Convert.ToHexString(sha.ComputeHash(ms.ToArray())).ToLowerInvariant();
        }
        catch
        {
            return "";
        }
    }

    private static List<(string full, string rel)> SaveFiles(string dir)
    {
        if (!Directory.Exists(dir)) return new List<(string, string)>();
        return Directory.GetFiles(dir, "*", SearchOption.AllDirectories)
            .Select(p => (full: p, rel: Path.GetRelativePath(dir, p).Replace('\\', '/')))
            .OrderBy(x => x.rel, StringComparer.Ordinal)
            .ToList();
    }

    private static byte[] BuildZip(string dir)
    {
        using var ms = new MemoryStream();
        using (var zip = new ZipArchive(ms, ZipArchiveMode.Create, true))
        {
            foreach (var f in SaveFiles(dir))
            {
                var entry = zip.CreateEntry(f.rel, CompressionLevel.Optimal);
                entry.LastWriteTime = new DateTimeOffset(2000, 1, 1, 0, 0, 0, TimeSpan.Zero);
                using var es = entry.Open();
                using var fs = File.OpenRead(f.full);
                fs.CopyTo(es);
            }
        }
        return ms.ToArray();
    }

    private static void ExtractZip(byte[] data, string saveDir)
    {
        using var ms = new MemoryStream(data, writable: false);
        using var zip = new ZipArchive(ms, ZipArchiveMode.Read);
        var entries = new List<(ZipArchiveEntry entry, string rel)>();
        foreach (var e in zip.Entries)
        {
            if (string.IsNullOrEmpty(e.Name)) continue;
            string rel = e.FullName.Replace('\\', '/');
            if (rel.StartsWith('/') || Path.IsPathRooted(rel))
                throw new InvalidDataException("ruta invalida en el guardado");
            var parts = rel.Split('/');
            if (parts.Any(p => p.Length == 0 || p == "." || p == ".."))
                throw new InvalidDataException("ruta invalida en el guardado");
            entries.Add((e, rel));
        }
        if (Directory.Exists(saveDir))
            Directory.Delete(saveDir, true);
        Directory.CreateDirectory(saveDir);
        string root = Path.GetFullPath(saveDir) + Path.DirectorySeparatorChar;
        foreach (var (entry, rel) in entries)
        {
            string full = Path.GetFullPath(Path.Combine(saveDir, rel.Replace('/', Path.DirectorySeparatorChar)));
            if (!full.StartsWith(root, StringComparison.Ordinal))
                throw new InvalidDataException("ruta invalida en el guardado");
            Directory.CreateDirectory(Path.GetDirectoryName(full)!);
            entry.ExtractToFile(full, true);
        }
    }

    private static CloudSaveState LoadState(string path)
    {
        try
        {
            if (File.Exists(path))
                return JsonSerializer.Deserialize<CloudSaveState>(File.ReadAllText(path)) ?? new CloudSaveState();
        }
        catch
        {
            // ignore corrupt state
        }
        return new CloudSaveState();
    }

    private static void SaveState(string path, CloudSaveState state)
    {
        try
        {
            Directory.CreateDirectory(Path.GetDirectoryName(path)!);
            File.WriteAllText(path, JsonSerializer.Serialize(state));
        }
        catch
        {
            // ignore
        }
    }

    private static async Task<(int status, JsonObject obj)> UploadAsync(string server, string token, byte[] zip)
    {
        try
        {
            using var req = new HttpRequestMessage(HttpMethod.Post, ApiClient.BuildUrl(server, "/api/account/save"));
            req.Headers.TryAddWithoutValidation("Authorization", "Bearer " + token);
            req.Content = new ByteArrayContent(zip);
            req.Content.Headers.ContentType = new System.Net.Http.Headers.MediaTypeHeaderValue("application/octet-stream");
            using var resp = await Http.SendAsync(req).ConfigureAwait(false);
            string text = await resp.Content.ReadAsStringAsync().ConfigureAwait(false);
            JsonObject obj = null;
            try { obj = JsonNode.Parse(text) as JsonObject; } catch { }
            return ((int)resp.StatusCode, obj);
        }
        catch
        {
            return (0, null);
        }
    }

    private static async Task<(int status, byte[] data)> DownloadAsync(string server, string token)
    {
        try
        {
            using var req = new HttpRequestMessage(HttpMethod.Get, ApiClient.BuildUrl(server, "/api/account/save/download"));
            req.Headers.TryAddWithoutValidation("Authorization", "Bearer " + token);
            using var resp = await Http.SendAsync(req).ConfigureAwait(false);
            byte[] data = await resp.Content.ReadAsByteArrayAsync().ConfigureAwait(false);
            return ((int)resp.StatusCode, data);
        }
        catch
        {
            return (0, null);
        }
    }

    public static async Task SyncBeforeAsync(AppPaths paths, LauncherConfig cfg)
    {
        try
        {
            string token = cfg.Account?.Token ?? "";
            string pid = cfg.Account?.Pid ?? "";
            if (string.IsNullOrEmpty(token) || string.IsNullOrEmpty(pid)) return;
            string folder = SaveFolder(paths, cfg);
            string saveDir = Path.Combine(paths.DataRoot, "user", folder);
            string statePath = Path.Combine(paths.DataRoot, "user", $".cloud_{pid}_{folder}.json");
            var state = LoadState(statePath);

            var metaResp = await ApiClient.SendAsync("GET", cfg.Server, "/api/account/save", token: token, timeoutSec: 8)
                .ConfigureAwait(false);
            if (!metaResp.Ok || metaResp.Obj == null) return;
            bool exists = ApiClient.JsonStr(metaResp.Obj, "exists") == "true";
            string serverSha = ApiClient.JsonStr(metaResp.Obj, "sha256");
            string localHash = HashDirectory(saveDir);
            bool localPresent = localHash.Length > 0;

            if (localPresent && localHash != state.LocalSha)
            {
                byte[] zip = BuildZip(saveDir);
                var (st, obj) = await UploadAsync(cfg.Server, token, zip).ConfigureAwait(false);
                if (st == 200 && obj != null && ApiClient.JsonStr(obj, "ok") == "true")
                {
                    state.LocalSha = localHash;
                    state.ServerSha = ApiClient.JsonStr(obj, "sha256");
                    SaveState(statePath, state);
                    LogStore.LogLine(paths, $"cloud save: subido guardado local ({zip.Length} B)");
                }
            }
            else if (exists && (serverSha != state.ServerSha || !localPresent))
            {
                var (st, data) = await DownloadAsync(cfg.Server, token).ConfigureAwait(false);
                if (st == 200 && data != null && data.Length > 0)
                {
                    ExtractZip(data, saveDir);
                    state.LocalSha = HashDirectory(saveDir);
                    state.ServerSha = serverSha;
                    SaveState(statePath, state);
                    LogStore.LogLine(paths, $"cloud save: descargado guardado del servidor ({data.Length} B)");
                }
            }
            else if (localPresent && !exists)
            {
                byte[] zip = BuildZip(saveDir);
                var (st, obj) = await UploadAsync(cfg.Server, token, zip).ConfigureAwait(false);
                if (st == 200 && obj != null && ApiClient.JsonStr(obj, "ok") == "true")
                {
                    state.LocalSha = localHash;
                    state.ServerSha = ApiClient.JsonStr(obj, "sha256");
                    SaveState(statePath, state);
                    LogStore.LogLine(paths, $"cloud save: subido guardado local ({zip.Length} B)");
                }
            }
        }
        catch
        {
            // cloud saves must never block playing
        }
    }

    public static async Task SyncAfterAsync(AppPaths paths, LauncherConfig cfg)
    {
        try
        {
            string token = cfg.Account?.Token ?? "";
            string pid = cfg.Account?.Pid ?? "";
            if (string.IsNullOrEmpty(token) || string.IsNullOrEmpty(pid)) return;
            string folder = SaveFolder(paths, cfg);
            string saveDir = Path.Combine(paths.DataRoot, "user", folder);
            string localHash = HashDirectory(saveDir);
            if (localHash.Length == 0) return;
            byte[] zip = BuildZip(saveDir);
            var (st, obj) = await UploadAsync(cfg.Server, token, zip).ConfigureAwait(false);
            if (st == 200 && obj != null && ApiClient.JsonStr(obj, "ok") == "true")
            {
                string statePath = Path.Combine(paths.DataRoot, "user", $".cloud_{pid}_{folder}.json");
                SaveState(statePath, new CloudSaveState
                {
                    LocalSha = localHash,
                    ServerSha = ApiClient.JsonStr(obj, "sha256"),
                });
                LogStore.LogLine(paths, $"cloud save: progreso subido ({zip.Length} B)");
            }
        }
        catch
        {
            // best effort
        }
    }
}
