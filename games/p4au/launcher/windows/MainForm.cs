using System.Diagnostics;
using System.Globalization;

namespace P4AuLauncher;

public partial class MainForm : Form
{
    internal static Image AppIconImage;
    internal static Icon AppIcon;

    private readonly AppPaths _paths;
    private LauncherConfig _cfg;
    private List<string> _users;
    private readonly Image _logoImage;
    private readonly Image _heroImage;

    private readonly Dictionary<string, NavButton> _navButtons = new();
    private readonly Dictionary<string, Panel> _views = new();
    private readonly string[] _navOrder = { "home", "online", "account", "install", "build", "graphics" };
    private readonly Dictionary<string, (string title, string sub)> _viewTitles = new()
    {
        ["home"] = ("Jugar", "Panel principal"),
        ["online"] = ("Online", "Servidor privado"),
        ["account"] = ("Cuenta", "Cuenta del servidor"),
        ["install"] = ("Instalar", "ROM y prod.keys"),
        ["build"] = ("Compilar", "Compilacion del juego"),
        ["graphics"] = ("Graficos", "Rendimiento y calidad"),
    };

    private SidebarPanel _sidebar;
    private Panel _topbar;
    private Panel _content;
    private Label _crumbTitle, _crumbSub;
    private PillLabel _chipServer, _chipPid;
    private SideStatus _sideStatus;
    private P4Button _btnUpdate, _btnQuit;
    private string _currentView = "home";
    private bool _probeBusy;
    private bool _accountBusy;
    private bool _launchBusy;
    private int _lastGameExitCode;

    public MainForm(AppPaths paths)
    {
        _paths = paths;
        _cfg = ConfigStore.Load(paths);
        _users = UserInfo.ReadUsers(paths);
        _logoImage = Theme.LoadEmbeddedImage("aigis_icon.png");
        _heroImage = Theme.LoadEmbeddedImage("aigis_hero.jpg");

        if (AppIconImage == null) AppIconImage = _logoImage;
        if (AppIcon == null && _logoImage != null)
        {
            try
            {
                using var bmp = new Bitmap(64, 64);
                using (var g = Graphics.FromImage(bmp))
                {
                    g.InterpolationMode = System.Drawing.Drawing2D.InterpolationMode.HighQualityBicubic;
                    g.DrawImage(_logoImage, 0, 0, 64, 64);
                }
                AppIcon = Icon.FromHandle(bmp.GetHicon());
            }
            catch
            {
                // optional window icon
            }
        }

        Icon = AppIcon;
        Text = $"P4AU Launcher {SelfUpdate.CurrentVersion} - Persona 4 Arena Ultimax";
        BackColor = Theme.Bg;
        ForeColor = Theme.Text;
        Font = Theme.F(9.5f);
        StartPosition = FormStartPosition.CenterScreen;
        ClientSize = new Size(1180, 690);
        MinimumSize = new Size(1000, 620);
        DoubleBuffered = true;
        KeyPreview = true;

        BuildShell();
        BuildPages();
        ApplyConfigToFields();
        ShowView("home");
        Shown += async (_, _) =>
        {
            RefreshState();
            await AutoLoginIfRememberedAsync();
            if (Environment.GetEnvironmentVariable("P4AU_NO_UPDATE_CHECK") != "1")
                await SelfUpdate.CheckAndPromptAsync(this, _paths, SetHeroStatus);
        };
    }

    private void BuildShell()
    {
        var root = new TableLayoutPanel
        {
            Dock = DockStyle.Fill,
            ColumnCount = 2,
            RowCount = 1,
            BackColor = Theme.Bg,
            Margin = Padding.Empty,
            Padding = Padding.Empty,
        };
        root.ColumnStyles.Add(new ColumnStyle(SizeType.Absolute, 230));
        root.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));

        _sidebar = new SidebarPanel { Dock = DockStyle.Fill, Logo = _logoImage };
        root.Controls.Add(_sidebar, 0, 0);

        var right = new TableLayoutPanel
        {
            Dock = DockStyle.Fill,
            ColumnCount = 1,
            RowCount = 2,
            BackColor = Theme.Bg,
            Margin = Padding.Empty,
            Padding = Padding.Empty,
        };
        right.RowStyles.Add(new RowStyle(SizeType.Absolute, 64));
        right.RowStyles.Add(new RowStyle(SizeType.Percent, 100));

        _topbar = new Panel { Dock = DockStyle.Fill, BackColor = Theme.Bg };
        _topbar.Paint += (_, e) =>
        {
            using var pen = new Pen(Theme.Line, 1f);
            e.Graphics.DrawLine(pen, 0, _topbar.Height - 1, _topbar.Width, _topbar.Height - 1);
        };
        _crumbTitle = Theme.MakeLabel("Jugar", 12.5f, Theme.Text, FontStyle.Bold);
        _crumbTitle.Location = new Point(28, 18);
        _crumbSub = Theme.MakeLabel("PANEL PRINCIPAL", 8f, Theme.Dim, FontStyle.Bold);
        _crumbSub.Location = new Point(110, 25);
        _topbar.Controls.Add(_crumbTitle);
        _topbar.Controls.Add(_crumbSub);

        _chipServer = new PillLabel();
        _chipPid = new PillLabel();
        _chipServer.SetText("Servidor " + _cfg.Server);
        _chipPid.SetText("PID " + _cfg.LocalPid);
        _topbar.Controls.Add(_chipServer);
        _topbar.Controls.Add(_chipPid);
        _topbar.Resize += (_, _) => LayoutTopbar();

        _content = new Panel { Dock = DockStyle.Fill, BackColor = Theme.Bg };
        right.Controls.Add(_topbar, 0, 0);
        right.Controls.Add(_content, 0, 1);
        root.Controls.Add(right, 1, 0);
        Controls.Add(root);

        string[] navLabels = { "01    Jugar", "02    Online", "03    Cuenta", "04    Instalar", "05    Compilar", "06    Graficos" };
        for (int i = 0; i < _navOrder.Length; i++)
        {
            string key = _navOrder[i];
            var btn = new NavButton(navLabels[i]);
            btn.Click += (_, _) => ShowView(key);
            _sidebar.Controls.Add(btn);
            _navButtons[key] = btn;
        }

        _sideStatus = new SideStatus();
        _sidebar.Controls.Add(_sideStatus);
        _sideStatus.Update("Comprobando...", _cfg.Server, null);

        _btnUpdate = new P4Button("Buscar actualización", ButtonKind.Ghost)
        {
            Font = Theme.F(8.5f, FontStyle.Bold),
            Radius = 10,
            BackColor = Theme.SidebarBg,
        };
        _btnUpdate.Click += async (_, _) =>
        {
            _btnUpdate.Enabled = false;
            try { await SelfUpdate.CheckAndPromptAsync(this, _paths, SetHeroStatus, true); }
            finally { if (!IsDisposed) _btnUpdate.Enabled = true; }
        };
        _btnQuit = new P4Button("Salir del launcher", ButtonKind.Ghost)
        {
            Font = Theme.F(8.5f, FontStyle.Bold),
            Radius = 10,
            BackColor = Theme.SidebarBg,
        };
        _btnQuit.Click += (_, _) => Close();
        _sidebar.Controls.Add(_btnUpdate);
        _sidebar.Controls.Add(_btnQuit);
        _sidebar.Resize += (_, _) => LayoutSidebar();
        LayoutSidebar();
    }

    private void SetHeroStatus(string text, Color color)
    {
        if (_heroStatusLabel != null)
        {
            _heroStatusLabel.Text = text ?? "";
            _heroStatusLabel.ForeColor = color;
        }
    }

    private void LayoutSidebar()
    {
        if (_sidebar == null) return;
        int y = 104;
        foreach (var key in _navOrder)
        {
            if (_navButtons.TryGetValue(key, out var btn))
                btn.SetBounds(16, y, 198, 42);
            y += 47;
        }
        int h = _sidebar.ClientSize.Height;
        const int updateH = 34;
        const int quitH = 36;
        const int statusH = 78;
        int quitY = h - 20 - quitH;
        int updateY = quitY - 8 - updateH;
        int statusY = updateY - 10 - statusH;
        if (_btnUpdate != null) _btnUpdate.SetBounds(16, updateY, 198, updateH);
        if (_btnQuit != null) _btnQuit.SetBounds(16, quitY, 198, quitH);
        if (_sideStatus != null) _sideStatus.SetBounds(16, statusY, 198, statusH);
    }

    private void LayoutTopbar()
    {
        if (_topbar == null || _chipServer == null || _chipPid == null) return;
        int right = _topbar.ClientSize.Width - 24;
        int y = 19;
        const int gap = 8;
        _chipPid.Location = new Point(Math.Max(0, right - _chipPid.Width), y);
        right -= _chipPid.Width + gap;
        _chipServer.Location = new Point(Math.Max(0, right - _chipServer.Width), y);
        if (_crumbSub != null && _crumbTitle != null)
        {
            _crumbSub.Location = new Point(_crumbTitle.Right + 12, 25);
        }
    }

    private void BuildPages()
    {
        var home = BuildHomeView();
        var online = BuildOnlineView();
        var account = BuildAccountView();
        var install = BuildInstallView();
        var build = BuildBuildView();
        var graphics = BuildGraphicsView();
        _views["home"] = home;
        _views["online"] = online;
        _views["account"] = account;
        _views["install"] = install;
        _views["build"] = build;
        _views["graphics"] = graphics;
        foreach (var view in _views.Values)
        {
            view.Dock = DockStyle.Fill;
            view.Visible = false;
            _content.Controls.Add(view);
        }
    }

    private void ShowView(string key)
    {
        if (!_views.ContainsKey(key)) return;
        foreach (var kv in _views) kv.Value.Visible = kv.Key == key;
        _currentView = key;
        foreach (var kv in _navButtons) kv.Value.Active = kv.Key == key;
        if (_viewTitles.TryGetValue(key, out var titleInfo))
        {
            _crumbTitle.Text = titleInfo.title;
            _crumbSub.Text = titleInfo.sub.ToUpperInvariant();
            LayoutTopbar();
        }
        switch (key)
        {
            case "home":
                LayoutHomeView();
                break;
            case "online":
                LayoutOnlineView();
                RebuildUserButtons();
                break;
            case "account":
                LayoutAccountView();
                if (_cfg.Account != null && _cfg.Account.Remember &&
                    (string.IsNullOrEmpty(_cfg.Account.Token) || string.IsNullOrEmpty(_cfg.Account.Pid)))
                    _ = AutoLoginIfRememberedAsync();
                break;
            case "install":
                LayoutInstallView();
                break;
            case "build":
                LayoutBuildView();
                break;
            case "graphics":
                LayoutGraphicsView();
                break;
        }
        RefreshState();
    }

    private void ApplyConfigToFields()
    {
        if (_tbServer == null) return;
        _tbServer.Value = _cfg.Server;
        _tbNncs1.Value = _cfg.Nncs1;
        _tbNncs2.Value = _cfg.Nncs2;
        _tbLocalPid.Value = _cfg.LocalPid;
        if (_tbRom != null) _tbRom.Value = _cfg.LastRom;
        if (_tbUpdate != null) _tbUpdate.Value = _cfg.LastUpdate;
        if (_tbKeys != null) _tbKeys.Value = _cfg.LastKeys;
        ApplyGraphicsToFields();
        if (_tbAccUser != null && _chkAccRemember != null)
        {
            _accountFieldsLoading = true;
            try
            {
                var acct = _cfg.Account ?? new AccountConfig();
                _tbAccUser.Value = acct.Username ?? "";
                _tbAccPass.Value = acct.Remember ? (acct.Password ?? "") : "";
                _chkAccRemember.Checked = acct.Remember;
            }
            finally
            {
                _accountFieldsLoading = false;
            }
        }
    }

    private bool SaveConfig()
    {
        if (ConfigStore.Save(_paths, _cfg)) return true;
        Dialogs.Info(this, "Configuracion", $"No se pudo guardar la configuracion en:\n{_paths.ConfigPath}", true);
        return false;
    }

    private void RefreshState()
    {
        if (IsDisposed) return;
        _users = UserInfo.ReadUsers(_paths);
        string oldPid = _cfg.LocalPid;
        string localPid = ConfigStore.EnsureLocalPid(_cfg);
        if (_cfg.LocalPid != oldPid) ConfigStore.Save(_paths, _cfg);
        var (idx, nick) = UserInfo.Selected(_users, _cfg);
        bool installed = File.Exists(_paths.GameExe);
        bool prepared = Directory.Exists(_paths.GenMain);
        bool hasAccount = !string.IsNullOrEmpty(_cfg.Account?.Pid);
        string effectivePid = hasAccount ? _cfg.Account.Pid : localPid;
        string accountText = hasAccount
            ? $"{DisplayName(_cfg.Account)} (PID {_cfg.Account.Pid})"
            : "Sin iniciar";

        _sideStatus.Update(installed ? "Juego listo" : "Juego sin instalar",
            _cfg.Server + "\nLauncher v" + SelfUpdate.CurrentVersion, installed);
        _chipServer.SetText("Servidor " + _cfg.Server);
        _chipPid.SetText("PID " + effectivePid);
        LayoutTopbar();

        RefreshHomeState(installed, prepared, nick, localPid, effectivePid, accountText);
        RefreshOnlineState(idx, nick, localPid, effectivePid, accountText);
        RefreshAccountState();
        RefreshInstallState(installed, prepared);
        RefreshBuildState(installed, prepared);
    }

    private static string DisplayName(AccountConfig acct)
    {
        if (acct == null) return "";
        if (!string.IsNullOrWhiteSpace(acct.Nickname)) return acct.Nickname;
        if (!string.IsNullOrWhiteSpace(acct.Username)) return acct.Username;
        return "Cuenta";
    }

    private async Task RunProbeAsync()
    {
        if (_probeBusy) return;
        _probeBusy = true;
        _btnHomeProbe.Enabled = false;
        _btnOnlineProbe.Enabled = false;
        SetOnlineResult("Comprobando servidor y NNCS...", Theme.Dim);
        _homeProbeResult.Text = "Comprobando conexion...";
        _homeProbeResult.ForeColor = Theme.Dim;
        try
        {
            string server = _cfg.Server, nncs1 = _cfg.Nncs1, nncs2 = _cfg.Nncs2;
            if (_currentView == "online")
            {
                if (!string.IsNullOrWhiteSpace(_tbServer.Value)) server = _tbServer.Value.Trim();
                if (!string.IsNullOrWhiteSpace(_tbNncs1.Value)) nncs1 = _tbNncs1.Value.Trim();
                if (!string.IsNullOrWhiteSpace(_tbNncs2.Value)) nncs2 = _tbNncs2.Value.Trim();
            }
            var res = await ApiClient.ProbeAsync(server, nncs1, nncs2);
            if (res.NexOk)
            {
                _cfg.LastMotd = res.Motd ?? "";
                ConfigStore.Save(_paths, _cfg);
            }
            _homeProbeResult.Text = res.Summary;
            _homeProbeResult.ForeColor = res.Ok ? Theme.Green : Theme.Red;
            SetOnlineResult(res.Details, res.Ok ? Theme.Green : Theme.Red);
            RefreshState();
        }
        finally
        {
            _probeBusy = false;
            _btnHomeProbe.Enabled = true;
            _btnOnlineProbe.Enabled = true;
        }
    }

    private bool SaveOnlineSettings()
    {
        string server = _tbServer.Value.Trim();
        string nncs1 = _tbNncs1.Value.Trim();
        string nncs2 = _tbNncs2.Value.Trim();
        if (server.Length == 0 || nncs1.Length == 0 || nncs2.Length == 0)
        {
            SetOnlineResult("Los tres campos (servidor NEX, NNCS 1 y NNCS 2) son obligatorios.", Theme.Red);
            return false;
        }
        _cfg.Server = server;
        _cfg.Nncs1 = nncs1;
        _cfg.Nncs2 = nncs2;
        if (!SaveConfig()) return false;
        RefreshState();
        SetOnlineResult("Configuracion guardada.", Theme.Green);
        return true;
    }

    private async void LaunchGame()
    {
        if (_launchBusy) return;
        if (!File.Exists(_paths.GameExe))
        {
            bool go = Dialogs.Confirm(this, "Jugar a P4AU",
                $"El juego todavia no esta instalado en este equipo.\n\nSe espera en:\n{_paths.GameExe}\n\n" +
                "Quieres ir a la pestana Instalar para importar tu ROM + update 1.0.2 y compilarlo?");
            if (go) ShowView("install");
            return;
        }
        bool inputsOk = !string.IsNullOrWhiteSpace(_cfg.LastRom) && File.Exists(_cfg.LastRom) &&
                        !string.IsNullOrWhiteSpace(_cfg.LastUpdate) && File.Exists(_cfg.LastUpdate) &&
                        !string.IsNullOrWhiteSpace(_cfg.LastKeys) && File.Exists(_cfg.LastKeys);
        if (!inputsOk)
        {
            bool go = Dialogs.Confirm(this, "Jugar a P4AU",
                "Falta la ROM base, la actualizacion 1.0.2 o prod.keys en la configuracion.\n\n" +
                "Quieres ir a la pestana Instalar para seleccionarlos y preparar el juego?");
            if (go) ShowView("install");
            return;
        }

        _launchBusy = true;
        try
        {
            string oldPid = _cfg.LocalPid;
            ConfigStore.EnsureLocalPid(_cfg);
            if (_cfg.LocalPid != oldPid) SaveConfig();
            LogStore.LogLine(_paths, "");
            LogStore.LogLine(_paths,
                $"=== {DateTime.Now:yyyy-MM-dd HH:mm:ss} launch game user={UserInfo.Selected(_users, _cfg).name} " +
                $"server={_cfg.Server} pid={(!string.IsNullOrEmpty(_cfg.Account?.Pid) ? _cfg.Account.Pid : _cfg.LocalPid)} ===");
            await CloudSave.SyncBeforeAsync(_paths, _cfg);
            _lastGameExitCode = 0;
            var proc = GameLauncher.Launch(_paths, _cfg, _users, out string pid, out string user);
            if (proc == null)
            {
                Dialogs.Info(this, "Jugar", "No se pudo iniciar el juego.", true);
                return;
            }
            if (_heroStatusLabel != null)
            {
                _heroStatusLabel.Text = $"Juego lanzado como {user} (PID {pid}).";
                _heroStatusLabel.ForeColor = Theme.Green;
            }
            try
            {
                proc.EnableRaisingEvents = true;
                if (proc.HasExited)
                {
                    try { _lastGameExitCode = proc.ExitCode; } catch { _lastGameExitCode = -1; }
                    AfterGameExit();
                }
                else
                {
                    proc.Exited += (_, _) =>
                    {
                        try { _lastGameExitCode = proc.ExitCode; } catch { _lastGameExitCode = -1; }
                        OnGameExited();
                    };
                    Hide();
                }
            }
            catch
            {
                // keep launcher visible if process events are unavailable
            }
        }
        catch (Exception ex)
        {
            Dialogs.Info(this, "Jugar", $"No se pudo lanzar el juego:\n{ex.Message}", true);
        }
        finally
        {
            _launchBusy = false;
        }
    }

    private void OnGameExited()
    {
        try
        {
            if (IsDisposed) return;
            if (IsHandleCreated && InvokeRequired)
                BeginInvoke(new Action(AfterGameExit));
            else
                AfterGameExit();
        }
        catch
        {
            // form is closing
        }
    }

    private static string ReadFileTail(string path, int maxChars)
    {
        try
        {
            if (!File.Exists(path)) return "";
            using var fs = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite);
            long n = Math.Min(fs.Length, maxChars);
            fs.Seek(-n, SeekOrigin.End);
            using var sr = new StreamReader(fs, System.Text.Encoding.UTF8);
            return sr.ReadToEnd();
        }
        catch
        {
            return "";
        }
    }

    private void AfterGameExit()
    {
        _ = CloudSave.SyncAfterAsync(_paths, _cfg);
        string nxTail = ReadFileTail(Path.Combine(_paths.DataRoot, "nx.log"), 6000);
        bool gameCrash = _lastGameExitCode != 0 || nxTail.Contains("CRASH:") || nxTail.Contains("fatal");
        if (gameCrash)
        {
            LogStore.LogLine(_paths, $"=== juego cerrado (codigo {_lastGameExitCode}) ===");
            if (!string.IsNullOrEmpty(nxTail))
                LogStore.LogLine(_paths, "=== nx.log (final) ===\n" + nxTail);
        }
        if (IsDisposed) return;
        try
        {
            Show();
            WindowState = FormWindowState.Normal;
            Activate();
        }
        catch
        {
            // ignore
        }
        if (_heroStatusLabel != null)
        {
            _heroStatusLabel.Text = gameCrash
                ? $"El juego se cerro (codigo {_lastGameExitCode}). Revisa la pestana Registro."
                : "Juego cerrado.";
            _heroStatusLabel.ForeColor = gameCrash ? Theme.Red : Theme.Dim;
        }
        RefreshState();
    }

    private void OpenPanel()
    {
        try
        {
            Process.Start(new ProcessStartInfo("http://127.0.0.1:8081/") { UseShellExecute = true });
        }
        catch (Exception ex)
        {
            Dialogs.Info(this, "Panel web", $"No se pudo abrir el navegador:\n{ex.Message}\n\nURL: http://127.0.0.1:8081/", true);
        }
    }

    private void ShowLogDialog()
    {
        string text = LogStore.ReadTail(_paths, 200000);
        if (string.IsNullOrEmpty(text))
        {
            Dialogs.Info(this, "Registro", "Todavia no hay registro.");
            return;
        }
        Dialogs.ShowText(this, "Registro del launcher", text);
    }

    private void AppendLogLineUi(TextBox box, string line)
    {
        if (IsDisposed || box == null || box.IsDisposed) return;
        if (InvokeRequired)
        {
            try
            {
                BeginInvoke(new Action(() => AppendLogLineUi(box, line)));
            }
            catch
            {
                // form closing
            }
            return;
        }
        try
        {
            box.AppendText((line ?? "") + "\r\n");
            box.SelectionStart = box.TextLength;
            box.ScrollToCaret();
        }
        catch
        {
            // ignore
        }
    }

    private void LoadLogTailInto(TextBox box)
    {
        try
        {
            string tail = LogStore.ReadTail(_paths, 12000);
            if (!string.IsNullOrEmpty(tail))
            {
                box.Text = tail.Replace("\r\n", "\n").Replace("\n", "\r\n");
                box.SelectionStart = box.TextLength;
                box.ScrollToCaret();
            }
        }
        catch
        {
            // ignore
        }
    }

    private void OpenExternalUrl(string url)
    {
        try
        {
            Process.Start(new ProcessStartInfo(url) { UseShellExecute = true });
        }
        catch (Exception ex)
        {
            Dialogs.Info(this, "Abrir enlace", $"No se pudo abrir:\n{url}\n\n{ex.Message}", true);
        }
    }
}
