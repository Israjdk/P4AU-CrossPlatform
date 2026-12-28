using System.Diagnostics;
using System.Globalization;
using System.Net;
using System.Net.Http;
using System.Net.Sockets;
using System.Security.Cryptography;
using System.Text;
using System.Text.Encodings.Web;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Text.Json.Serialization;

namespace P4AuLauncher;

public static class Defaults
{
    public const string Server = "189.49.111.202:8080";
    public const string Nncs1 = "189.49.111.202:10025";
    public const string Nncs2 = "189.49.111.202:10025";
    public const string GameTitle = "010075A016A3A000";
    public const long GenericPidPrefix = 0x4000000000000000L;
}

public sealed class AppPaths
{
    public string Root { get; init; } = "";
    public string DataRoot { get; init; } = "";
    public string ConfigPath => Path.Combine(DataRoot, "launcher.json");
    public string LogPath => Path.Combine(DataRoot, "launcher_install.log");
    public string GameExe => Path.Combine(DataRoot, "build", "p4au.exe");
    public string UsersPath => Path.Combine(DataRoot, "users.txt");
    public string GenMain => Path.Combine(DataRoot, "gen", "main");
    public string ToolsDir => Path.Combine(Root, "games", "p4au", "tools");
}

public static class PathResolver
{
    private static bool IsRoot(string dir)
    {
        if (string.IsNullOrWhiteSpace(dir)) return false;
        try
        {
            return File.Exists(Path.Combine(dir, "CMakeLists.txt"))
                   && Directory.Exists(Path.Combine(dir, "games", "p4au"))
                   && Directory.Exists(Path.Combine(dir, "runtime"));
        }
        catch
        {
            return false;
        }
    }

    private static string WalkUp(string start)
    {
        if (string.IsNullOrWhiteSpace(start)) return null;
        try
        {
            var dir = new DirectoryInfo(Path.GetFullPath(start));
            for (int i = 0; i < 12 && dir != null; i++, dir = dir.Parent)
            {
                if (IsRoot(dir.FullName)) return dir.FullName;
            }
        }
        catch
        {
            // ignore invalid paths
        }
        return null;
    }

    private static string SavedRootFile =>
        Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), "P4AU", "root.txt");

    private static string ReadSavedRoot()
    {
        try
        {
            var file = SavedRootFile;
            if (File.Exists(file))
            {
                var root = File.ReadAllText(file).Trim();
                if (IsRoot(root)) return root;
            }
        }
        catch
        {
            // ignore
        }
        return null;
    }

    private static void SaveRoot(string root)
    {
        try
        {
            var file = SavedRootFile;
            Directory.CreateDirectory(Path.GetDirectoryName(file)!);
            File.WriteAllText(file, root);
        }
        catch
        {
            // not critical
        }
    }

    public static AppPaths Resolve()
    {
        string root = null;
        var envRoot = Environment.GetEnvironmentVariable("P4AU_ROOT");
        if (IsRoot(envRoot)) root = Path.GetFullPath(envRoot);
        if (root == null) root = WalkUp(AppContext.BaseDirectory);
        if (root == null) root = WalkUp(Environment.CurrentDirectory);
        if (root == null) root = ReadSavedRoot();
        if (root == null)
        {
            using var dlg = new FolderBrowserDialog
            {
                Description = "Selecciona la carpeta del repositorio de P4AU (donde esta CMakeLists.txt)",
                UseDescriptionForTitle = true,
            };
            if (dlg.ShowDialog() != DialogResult.OK) return null;
            if (!IsRoot(dlg.SelectedPath))
            {
                MessageBox.Show("Esa carpeta no parece el repositorio de P4AU (falta CMakeLists.txt / games / runtime).",
                    "P4AU Launcher", MessageBoxButtons.OK, MessageBoxIcon.Error);
                return null;
            }
            root = Path.GetFullPath(dlg.SelectedPath);
            SaveRoot(root);
        }

        string dataRoot = Environment.GetEnvironmentVariable("NX_DATA_ROOT");
        if (string.IsNullOrWhiteSpace(dataRoot))
            dataRoot = Path.Combine(root, "private", "p4au");
        dataRoot = Path.GetFullPath(dataRoot);
        try { Directory.CreateDirectory(dataRoot); } catch { /* surfaced later */ }
        return new AppPaths { Root = root, DataRoot = dataRoot };
    }
}

public sealed class AccountConfig
{
    [JsonPropertyName("pid")] public string Pid { get; set; } = "";
    [JsonPropertyName("token")] public string Token { get; set; } = "";
    [JsonPropertyName("nickname")] public string Nickname { get; set; } = "";
    [JsonPropertyName("username")] public string Username { get; set; } = "";
    [JsonPropertyName("remember")] public bool Remember { get; set; }
    [JsonPropertyName("password")] public string Password { get; set; } = "";
}

public sealed class LauncherConfig
{
    [JsonPropertyName("server")] public string Server { get; set; } = Defaults.Server;
    [JsonPropertyName("nncs1")] public string Nncs1 { get; set; } = Defaults.Nncs1;
    [JsonPropertyName("nncs2")] public string Nncs2 { get; set; } = Defaults.Nncs2;
    [JsonPropertyName("user_index")] public int UserIndex { get; set; }
    [JsonPropertyName("account")] public AccountConfig Account { get; set; } = new();
    [JsonPropertyName("local_pid")] public string LocalPid { get; set; } = "";
    [JsonPropertyName("last_motd")] public string LastMotd { get; set; } = "";
    [JsonPropertyName("last_rom")] public string LastRom { get; set; } = "";
    [JsonPropertyName("last_update")] public string LastUpdate { get; set; } = "";
    [JsonPropertyName("last_keys")] public string LastKeys { get; set; } = "";
    // Graphics settings (same idea as the Android launcher's performance mode). Defaults keep the original PC
    // quality: scene scale 1.0, high quality, FPS counter on, windowed.
    [JsonPropertyName("scene_scale")] public string SceneScale { get; set; } = "1.0";
    [JsonPropertyName("graphics")] public string Graphics { get; set; } = "high";
    [JsonPropertyName("show_fps")] public bool ShowFps { get; set; } = true;
    [JsonPropertyName("fullscreen")] public bool Fullscreen { get; set; }
    // Optimization mode: 50% scene, low LOD, no bloom/shadows, automatic frame skip and no FPS overlay (for weak PCs).
    [JsonPropertyName("opt_mode")] public bool OptMode { get; set; }
    // Custom OST: plays the MP3/WAV files in private\p4au\custom_ost over the game's music (originals untouched).
    [JsonPropertyName("ost_enabled")] public bool OstEnabled { get; set; }
}

public static class ConfigStore
{
    public static readonly JsonSerializerOptions JsonOptions = new()
    {
        WriteIndented = true,
        Encoder = JavaScriptEncoder.UnsafeRelaxedJsonEscaping,
    };

    public static LauncherConfig Load(AppPaths paths)
    {
        var cfg = new LauncherConfig();
        try
        {
            if (File.Exists(paths.ConfigPath))
            {
                var parsed = JsonSerializer.Deserialize<LauncherConfig>(File.ReadAllText(paths.ConfigPath), JsonOptions);
                if (parsed != null) cfg = parsed;
            }
        }
        catch
        {
            cfg = new LauncherConfig();
        }

        if (string.IsNullOrWhiteSpace(cfg.Server)) cfg.Server = Defaults.Server;
        if (string.IsNullOrWhiteSpace(cfg.Nncs1)) cfg.Nncs1 = Defaults.Nncs1;
        if (string.IsNullOrWhiteSpace(cfg.Nncs2)) cfg.Nncs2 = Defaults.Nncs2;
        cfg.Server = cfg.Server.Trim();
        cfg.Nncs1 = cfg.Nncs1.Trim();
        cfg.Nncs2 = cfg.Nncs2.Trim();
        cfg.Account ??= new AccountConfig();
        cfg.Account.Pid ??= "";
        cfg.Account.Token ??= "";
        cfg.Account.Nickname ??= "";
        cfg.Account.Username ??= "";
        cfg.Account.Password ??= "";
        if (!cfg.Account.Remember) cfg.Account.Password = "";
        cfg.LastMotd ??= "";
        cfg.LastRom ??= "";
        cfg.LastUpdate ??= "";
        cfg.LastKeys ??= "";
        cfg.LocalPid ??= "";
        cfg.SceneScale = cfg.SceneScale == "0.75" || cfg.SceneScale == "0.5" ? cfg.SceneScale : "1.0";
        cfg.Graphics = (cfg.Graphics ?? "high").Trim().ToLowerInvariant();
        if (cfg.Graphics != "medium" && cfg.Graphics != "low") cfg.Graphics = "high";

        string oldPid = cfg.LocalPid;
        EnsureLocalPid(cfg);
        if (cfg.LocalPid != oldPid) Save(paths, cfg);
        return cfg;
    }

    public static bool Save(AppPaths paths, LauncherConfig cfg)
    {
        try
        {
            Directory.CreateDirectory(paths.DataRoot);
            string tmp = paths.ConfigPath + ".tmp";
            File.WriteAllText(tmp, JsonSerializer.Serialize(cfg, JsonOptions) + "\n", new UTF8Encoding(false));
            File.Move(tmp, paths.ConfigPath, true);
            return true;
        }
        catch
        {
            return false;
        }
    }

    private static string NewLocalPid()
    {
        byte[] bytes = new byte[8];
        RandomNumberGenerator.Fill(bytes);
        ulong raw = BitConverter.ToUInt64(bytes, 0) & 0x3FFFFFFFFFFFFFFFUL;
        long pid = unchecked((long)((ulong)Defaults.GenericPidPrefix | raw));
        return pid.ToString(CultureInfo.InvariantCulture);
    }

    public static string EnsureLocalPid(LauncherConfig cfg, bool force = false)
    {
        string current = (cfg.LocalPid ?? "").Trim();
        if (!force && current.Length > 0 && ulong.TryParse(current, NumberStyles.None,
                CultureInfo.InvariantCulture, out ulong value) && value > 0)
        {
            cfg.LocalPid = current;
            return current;
        }
        string pid = NewLocalPid();
        cfg.LocalPid = pid;
        return pid;
    }
}

public sealed class LocalUserRecord
{
    public ulong Hi { get; set; }
    public ulong Lo { get; set; }
    public string Nickname { get; set; } = "";
    public string UidHex => Hi.ToString("x16", CultureInfo.InvariantCulture) +
                            Lo.ToString("x16", CultureInfo.InvariantCulture);
}

public static class UserInfo
{
    public const ulong UserUidHi = 0x4E58485553455231UL; // "NXHUSER1" (runtime/src/users.cpp)
    public const int MaxUsers = 8;

    private static string TruncateUtf8(string value, int maxBytes)
    {
        if (Encoding.UTF8.GetByteCount(value) <= maxBytes) return value;
        var sb = new StringBuilder();
        int used = 0;
        foreach (var rune in value.EnumerateRunes())
        {
            int n = rune.Utf8SequenceLength;
            if (used + n > maxBytes) break;
            sb.Append(rune.ToString());
            used += n;
        }
        return sb.ToString();
    }

    public static List<LocalUserRecord> ReadRecords(AppPaths paths)
    {
        var records = new List<LocalUserRecord>();
        try
        {
            if (!File.Exists(paths.UsersPath)) return records;
            foreach (var raw in File.ReadAllLines(paths.UsersPath))
            {
                string line = raw.TrimEnd('\r');
                if (line.Length < 33 || line[32] != ' ') continue;
                if (!ulong.TryParse(line[..16], NumberStyles.HexNumber, CultureInfo.InvariantCulture, out ulong hi) ||
                    !ulong.TryParse(line[16..32], NumberStyles.HexNumber, CultureInfo.InvariantCulture, out ulong lo))
                    continue;
                if (hi == 0 && lo == 0) continue;
                string nick = TruncateUtf8(line[33..], 31);
                if (nick.Length == 0) continue;
                records.Add(new LocalUserRecord { Hi = hi, Lo = lo, Nickname = nick });
                if (records.Count >= MaxUsers) break;
            }
        }
        catch
        {
            // ignore unreadable users.txt
        }
        return records;
    }

    public static List<string> ReadUsers(AppPaths paths)
    {
        return ReadRecords(paths).Select(r => r.Nickname).ToList();
    }

    private static void WriteRecords(AppPaths paths, IReadOnlyList<LocalUserRecord> records)
    {
        Directory.CreateDirectory(paths.DataRoot);
        string tmp = paths.UsersPath + ".tmp";
        var sb = new StringBuilder();
        foreach (var rec in records)
            sb.Append(rec.UidHex).Append(' ').Append(rec.Nickname).Append('\n');
        File.WriteAllText(tmp, sb.ToString(), new UTF8Encoding(false));
        File.Move(tmp, paths.UsersPath, true);
    }

    public static string AddUser(AppPaths paths, string name, out int newIndex)
    {
        newIndex = -1;
        name = (name ?? "").Trim();
        if (name.Length == 0) return "El nombre de usuario no puede estar vacio.";
        if (name.Any(ch => ch < 32 || ch == 127))
            return "El nombre contiene caracteres no validos.";
        if (Encoding.UTF8.GetByteCount(name) > 31)
            return "El nombre es demasiado largo (maximo 31 caracteres).";
        var records = ReadRecords(paths);
        if (records.Count >= MaxUsers)
            return "Ya hay 8 usuarios locales (maximo de la consola).";
        if (records.Any(r => string.Equals(r.Nickname, name, StringComparison.OrdinalIgnoreCase)))
            return "Ya existe un usuario local con ese nombre.";
        ulong hi = records.Count > 0 && records[0].Hi != 0 ? records[0].Hi : UserUidHi;
        ulong lo = 1;
        if (records.Count > 0)
        {
            ulong maxLo = records.Max(r => r.Lo);
            if (maxLo == ulong.MaxValue) return "No quedan identificadores de usuario disponibles.";
            lo = maxLo + 1;
        }
        try
        {
            records.Add(new LocalUserRecord { Hi = hi, Lo = lo, Nickname = name });
            WriteRecords(paths, records);
            newIndex = records.Count - 1;
            return null;
        }
        catch (Exception ex)
        {
            return "No se pudo guardar users.txt: " + ex.Message;
        }
    }

    public static string DeleteUser(AppPaths paths, int index)
    {
        var records = ReadRecords(paths);
        if (index < 0 || index >= records.Count) return "Usuario local no valido.";
        var removed = records[index];
        records.RemoveAt(index);
        try
        {
            WriteRecords(paths, records);
        }
        catch (Exception ex)
        {
            return "No se pudo guardar users.txt: " + ex.Message;
        }
        try
        {
            string folder = (removed.Hi == UserUidHi && removed.Lo == 1) ? "save" : "save_" + removed.UidHex;
            string baseDir = Path.GetFullPath(Path.Combine(paths.DataRoot, "user"));
            string target = Path.GetFullPath(Path.Combine(baseDir, folder));
            if (target.StartsWith(baseDir + Path.DirectorySeparatorChar, StringComparison.Ordinal) &&
                Directory.Exists(target))
                Directory.Delete(target, true);
        }
        catch
        {
            // deleting the save folder is best effort
        }
        return null;
    }

    public static (int index, string name) Selected(IReadOnlyList<string> users, LauncherConfig cfg)
    {
        if (users.Count == 0) return (0, "Por defecto");
        int n = users.Count;
        int idx = ((cfg.UserIndex % n) + n) % n;
        return (idx, users[idx]);
    }
}

public sealed class ApiResult
{
    public int Status { get; set; }
    public JsonObject Obj { get; set; }
    public string Error { get; set; }

    public bool Ok => Status >= 200 && Status < 300 && string.IsNullOrEmpty(Error);
}

public sealed class ProbeResult
{
    public bool Ok { get; set; }
    public bool NexOk { get; set; }
    public bool Nncs1Ok { get; set; }
    public bool Nncs2Ok { get; set; }
    public bool Distinct { get; set; }
    public string Summary { get; set; } = "";
    public string Details { get; set; } = "";
    public string ServerName { get; set; } = "";
    public string Motd { get; set; } = "";
    public string PlayersOnline { get; set; } = "";
    public string RoomsOnline { get; set; } = "";
}

public static class ApiClient
{
    private static readonly HttpClient Http = CreateHttp();

    private static HttpClient CreateHttp()
    {
        var handler = new SocketsHttpHandler
        {
            UseProxy = false,
            ConnectTimeout = TimeSpan.FromSeconds(4),
            PooledConnectionLifetime = TimeSpan.FromMinutes(5),
        };
        return new HttpClient(handler) { Timeout = TimeSpan.FromSeconds(10) };
    }

    public static (string host, int port) SplitHostPort(string addr, int defaultPort)
    {
        string s = (addr ?? "").Trim().TrimEnd('/');
        if (s.StartsWith("http://", StringComparison.OrdinalIgnoreCase)) s = s[7..];
        if (s.StartsWith("https://", StringComparison.OrdinalIgnoreCase)) s = s[8..];
        if (s.StartsWith("["))
        {
            int end = s.IndexOf(']');
            if (end > 0)
            {
                string host = s[1..end];
                if (end + 1 < s.Length && s[end + 1] == ':' &&
                    int.TryParse(s[(end + 2)..], NumberStyles.None, CultureInfo.InvariantCulture, out int p6))
                    return (host, p6);
                return (host, defaultPort);
            }
        }
        int colon = s.LastIndexOf(':');
        if (colon > 0 && s.IndexOf(':') == colon)
        {
            if (int.TryParse(s[(colon + 1)..], NumberStyles.None, CultureInfo.InvariantCulture, out int port))
                return (s[..colon], port);
        }
        return (s, defaultPort);
    }

    public static string BuildUrl(string server, string path)
    {
        var (host, port) = SplitHostPort(server, 8080);
        string h = host.Contains(':') && !host.StartsWith("[") ? $"[{host}]" : host;
        return $"http://{h}:{port}{path}";
    }

    public static async Task<ApiResult> SendAsync(string method, string server, string path,
        JsonObject payload = null, string token = "", int timeoutSec = 8)
    {
        var result = new ApiResult();
        try
        {
            using var req = new HttpRequestMessage(new HttpMethod(method), BuildUrl(server, path));
            req.Headers.TryAddWithoutValidation("Accept", "application/json");
            if (!string.IsNullOrEmpty(token))
                req.Headers.TryAddWithoutValidation("Authorization", "Bearer " + token);
            if (payload != null)
                req.Content = new StringContent(payload.ToJsonString(), Encoding.UTF8, "application/json");
            using var cts = new CancellationTokenSource(TimeSpan.FromSeconds(timeoutSec));
            using var resp = await Http.SendAsync(req, cts.Token).ConfigureAwait(false);
            string text = await resp.Content.ReadAsStringAsync(cts.Token).ConfigureAwait(false);
            result.Status = (int)resp.StatusCode;
            try { result.Obj = JsonNode.Parse(text) as JsonObject; } catch { result.Obj = null; }

            if (result.Obj != null)
            {
                string err = JsonStr(result.Obj, "error");
                if (!string.IsNullOrEmpty(err)) result.Error = err;
                if (result.Obj["ok"] is JsonValue okv && okv.TryGetValue(out bool okb) && !okb)
                {
                    if (string.IsNullOrEmpty(result.Error))
                        result.Error = "operacion rechazada";
                }
            }
            if (string.IsNullOrEmpty(result.Error) && result.Status >= 400)
                result.Error = "HTTP " + result.Status.ToString(CultureInfo.InvariantCulture);
            if (result.Obj == null && result.Status < 400)
                result.Error = "respuesta no JSON";
        }
        catch (OperationCanceledException)
        {
            result.Status = 0;
            result.Error = "tiempo de espera agotado";
        }
        catch (Exception ex)
        {
            result.Status = 0;
            result.Error = ex.Message;
        }
        return result;
    }

    public static string JsonStr(JsonObject obj, string key)
    {
        if (obj == null || !obj.TryGetPropertyValue(key, out var node) || node == null) return "";
        if (node is JsonValue val)
        {
            if (val.TryGetValue(out string s)) return s ?? "";
            if (val.TryGetValue(out long l)) return l.ToString(CultureInfo.InvariantCulture);
            if (val.TryGetValue(out int i)) return i.ToString(CultureInfo.InvariantCulture);
            if (val.TryGetValue(out bool b)) return b ? "true" : "false";
        }
        return node.ToJsonString();
    }

    public static async Task<bool> UdpProbeAsync(string host, int port, int timeoutMs = 700)
    {
        try
        {
            IPAddress addr;
            if (!IPAddress.TryParse(host, out addr))
            {
                var addrs = await Dns.GetHostAddressesAsync(host).ConfigureAwait(false);
                addr = addrs.FirstOrDefault(a => a.AddressFamily == AddressFamily.InterNetwork)
                       ?? addrs.FirstOrDefault();
            }
            if (addr == null) return false;
            using var udp = new UdpClient(addr.AddressFamily);
            byte[] probe = new byte[16];
            probe[3] = 0x65;
            await udp.SendAsync(probe, probe.Length, new IPEndPoint(addr, port)).ConfigureAwait(false);
            using var cts = new CancellationTokenSource(timeoutMs);
            var response = await udp.ReceiveAsync(cts.Token).ConfigureAwait(false);
            var data = response.Buffer;
            return data.Length >= 16 && data[0] == 0 && data[1] == 0 && data[2] == 0 && data[3] == 0x65;
        }
        catch
        {
            return false;
        }
    }

    public static async Task<ProbeResult> ProbeAsync(string server, string nncs1, string nncs2)
    {
        var commTask = SendAsync("GET", server, "/api/community", timeoutSec: 4);
        var (h1, p1) = SplitHostPort(nncs1, 10025);
        var (h2, p2) = SplitHostPort(nncs2, 10025);
        var n1Task = UdpProbeAsync(h1, p1);
        var n2Task = UdpProbeAsync(h2, p2);
        var comm = await commTask.ConfigureAwait(false);
        bool n1 = await n1Task.ConfigureAwait(false);
        bool n2 = await n2Task.ConfigureAwait(false);
        bool nexOk = comm.Ok;

        var res = new ProbeResult();
        res.NexOk = nexOk;
        res.Nncs1Ok = n1;
        res.Nncs2Ok = n2;
        res.Distinct = !string.IsNullOrEmpty(h1) && !string.IsNullOrEmpty(h2) && h1 != h2;
        res.Ok = nexOk && n1 && n2;

        var lines = new List<string>();
        lines.Add($"Servidor NEX ({server}): {(nexOk ? "OK" : "FALLA")}");
        if (nexOk)
        {
            res.ServerName = JsonStr(comm.Obj, "name");
            res.Motd = JsonStr(comm.Obj, "motd");
            res.PlayersOnline = JsonStr(comm.Obj, "players_online");
            res.RoomsOnline = JsonStr(comm.Obj, "rooms_online");
            lines.Add($"  Nombre: {(res.ServerName.Length > 0 ? res.ServerName : "?")}");
            lines.Add($"  MOTD: {res.Motd}");
            lines.Add($"  Jugadores online: {(res.PlayersOnline.Length > 0 ? res.PlayersOnline : "?")} - Salas: {(res.RoomsOnline.Length > 0 ? res.RoomsOnline : "?")}");
        }
        else
        {
            lines.Add($"  Detalle: {(string.IsNullOrEmpty(comm.Error) ? "HTTP " + comm.Status : comm.Error)}");
        }
        lines.Add($"NNCS 1 ({h1}:{p1} UDP): {(n1 ? "OK" : "FALLA")}");
        lines.Add($"NNCS 2 ({h2}:{p2} UDP): {(n2 ? "OK" : "FALLA")}");
        if (!res.Distinct)
            lines.Add("NOTA: NNCS 1 y NNCS 2 comparten IP (valido con udp_bind_address en el servidor).");
        res.Details = string.Join("\n", lines);
        res.Summary = $"NEX {(nexOk ? "OK" : "FALLA")} - NNCS 1 {(n1 ? "OK" : "FALLA")} - NNCS 2 {(n2 ? "OK" : "FALLA")}";
        return res;
    }
}

public static class LogStore
{
    private static readonly UTF8Encoding Utf8NoBom = new(false);

    public static void LogLine(AppPaths paths, string line)
    {
        try
        {
            Directory.CreateDirectory(paths.DataRoot);
            File.AppendAllText(paths.LogPath, line + "\n", Utf8NoBom);
        }
        catch
        {
            // logging must never crash the launcher
        }
    }

    public static string ReadTail(AppPaths paths, int maxChars = 16000)
    {
        try
        {
            if (!File.Exists(paths.LogPath)) return "";
            string text = File.ReadAllText(paths.LogPath, Encoding.UTF8);
            return text.Length > maxChars ? text[^maxChars..] : text;
        }
        catch
        {
            return "";
        }
    }
}

public static class GameLauncher
{
    public static Process Launch(AppPaths paths, LauncherConfig cfg, IReadOnlyList<string> users,
        out string effectivePid, out string userName)
    {
        bool hasVulkan;
        try { hasVulkan = System.Runtime.InteropServices.NativeLibrary.TryLoad("vulkan-1.dll", out _); }
        catch { hasVulkan = false; }
        if (!hasVulkan)
            throw new InvalidOperationException("No se encontro Vulkan (vulkan-1.dll). Instala o actualiza el driver de tu GPU.");

        string localPid = ConfigStore.EnsureLocalPid(cfg);
        var (idx, nick) = UserInfo.Selected(users, cfg);
        var acct = cfg.Account ?? new AccountConfig();
        bool hasAccount = !string.IsNullOrEmpty(acct.Pid);
        effectivePid = hasAccount ? acct.Pid : localPid;
        userName = nick;

        var psi = new ProcessStartInfo
        {
            FileName = paths.GameExe,
            WorkingDirectory = paths.Root,
            UseShellExecute = false,
        };
        psi.Environment["NX_DATA_ROOT"] = paths.DataRoot;
        psi.Environment["NX_USER"] = (idx + 1).ToString(CultureInfo.InvariantCulture);
        psi.Environment["NX_MEM_LIMIT_GB"] = "10";
        psi.Environment["NX_GPU"] = "discrete";
        psi.Environment["NX_FPS_CAP"] = "60";
        psi.Environment["NX_HANDHELD"] = "1";
        // Graphics settings from the Graficos page (defaults: 100%, high quality, FPS on, windowed).
        bool opt = cfg.OptMode;
        string scene = opt ? "0.5" : cfg.SceneScale == "0.75" || cfg.SceneScale == "0.5" ? cfg.SceneScale : "1.0";
        string graphics = opt ? "low" : cfg.Graphics == "medium" || cfg.Graphics == "low" ? cfg.Graphics : "high";
        if (opt) psi.Environment["NX_OPTIMIZED"] = "1";
        else psi.Environment.Remove("NX_OPTIMIZED");
        psi.Environment["NX_SCENE_SCALE"] = scene;
        psi.Environment["NX_PERF_MODE"] = scene == "1.0" ? "0" : "1";
        psi.Environment["NX_LOD_BIAS"] = graphics == "low" ? "1" : graphics == "medium" ? "0.5" : "0";
        psi.Environment["NX_SHOW_FPS"] = cfg.ShowFps && !opt ? "1" : "0";
        psi.Environment["NX_OST_ENABLED"] = cfg.OstEnabled ? "1" : "0";
        if (cfg.Fullscreen) psi.Environment["NX_FULLSCREEN"] = "1";
        else psi.Environment.Remove("NX_FULLSCREEN");
        psi.Environment["NX_LOG"] = Path.Combine(paths.DataRoot, "nx.log");
        // Read the base game + update 1.0.2 directly from the player's NSP/XCI (in place).
        if (!string.IsNullOrWhiteSpace(cfg.LastRom) && File.Exists(cfg.LastRom) &&
            !string.IsNullOrWhiteSpace(cfg.LastUpdate) && File.Exists(cfg.LastUpdate) &&
            !string.IsNullOrWhiteSpace(cfg.LastKeys) && File.Exists(cfg.LastKeys))
        {
            psi.Environment["NX_GAME_NSP"] = cfg.LastRom;
            psi.Environment["NX_UPDATE_NSP"] = cfg.LastUpdate;
            psi.Environment["NX_KEYS"] = cfg.LastKeys;
            psi.Environment["NX_TITLE_KEYS"] = cfg.LastKeys;
        }
        string server = string.IsNullOrWhiteSpace(cfg.Server) ? Defaults.Server : cfg.Server;
        string nncs1 = string.IsNullOrWhiteSpace(cfg.Nncs1) ? Defaults.Nncs1 : cfg.Nncs1;
        string nncs2 = string.IsNullOrWhiteSpace(cfg.Nncs2) ? Defaults.Nncs2 : cfg.Nncs2;
        psi.Environment["NX_NET_DNS"] =
            $"nncs1-%.n.n.srv.nintendo.net={nncs1},nncs2-%.n.n.srv.nintendo.net={nncs2},*={server}";
        psi.Environment["NX_NEX_PID"] = effectivePid;
        if (hasAccount && !string.IsNullOrEmpty(acct.Token))
            psi.Environment["NX_NEX_TOKEN"] = acct.Token;
        else
            psi.Environment.Remove("NX_NEX_TOKEN");
        return Process.Start(psi);
    }
}

public static class ScriptRunner
{
    public static async Task<int> RunPowerShellAsync(AppPaths paths, string scriptName, string title,
        IReadOnlyList<string> scriptArgs, Action<string> onLine)
    {
        string scriptPath = Path.Combine(paths.ToolsDir, scriptName);
        if (!File.Exists(scriptPath))
        {
            onLine($"ERROR: no se encontro el script {scriptPath}");
            return 1;
        }

        LogStore.LogLine(paths, "");
        LogStore.LogLine(paths, $"=== {DateTime.Now:yyyy-MM-dd HH:mm:ss} {title} ===");
        string commandLine = "powershell -NoProfile -ExecutionPolicy Bypass -File \"" + scriptPath + "\"";
        foreach (var a in scriptArgs) commandLine += " \"" + a + "\"";
        LogStore.LogLine(paths, "$ " + commandLine);
        onLine("=== " + title + " ===");

        Process proc = null;
        Exception lastError = null;
        foreach (var shell in new[] { "powershell.exe", "pwsh.exe" })
        {
            try
            {
                var psi = new ProcessStartInfo
                {
                    FileName = shell,
                    WorkingDirectory = paths.Root,
                    UseShellExecute = false,
                    CreateNoWindow = true,
                    RedirectStandardOutput = true,
                    RedirectStandardError = true,
                };
                psi.ArgumentList.Add("-NoProfile");
                psi.ArgumentList.Add("-ExecutionPolicy");
                psi.ArgumentList.Add("Bypass");
                psi.ArgumentList.Add("-File");
                psi.ArgumentList.Add(scriptPath);
                foreach (var a in scriptArgs) psi.ArgumentList.Add(a);
                psi.Environment["PYTHONUNBUFFERED"] = "1";
                psi.Environment["PYTHONIOENCODING"] = "utf-8";
                proc = Process.Start(psi);
                if (proc != null) break;
            }
            catch (Exception ex)
            {
                lastError = ex;
                proc = null;
            }
        }

        if (proc == null)
        {
            string msg = "ERROR: no se pudo iniciar PowerShell (powershell.exe / pwsh.exe): " +
                         (lastError?.Message ?? "no disponible");
            LogStore.LogLine(paths, msg);
            onLine(msg);
            return 1;
        }

        void Emit(string line)
        {
            if (line == null) return;
            LogStore.LogLine(paths, line);
            try { onLine(line); } catch { /* ignore UI errors */ }
        }

        var outTask = Task.Run(async () =>
        {
            string line;
            while ((line = await proc.StandardOutput.ReadLineAsync().ConfigureAwait(false)) != null)
                Emit(line);
        });
        var errTask = Task.Run(async () =>
        {
            string line;
            while ((line = await proc.StandardError.ReadLineAsync().ConfigureAwait(false)) != null)
                Emit(line);
        });
        await Task.WhenAll(outTask, errTask).ConfigureAwait(false);
        await proc.WaitForExitAsync().ConfigureAwait(false);
        int rc = proc.ExitCode;
        Emit($"### exit code {rc}");
        proc.Dispose();
        return rc;
    }
}
