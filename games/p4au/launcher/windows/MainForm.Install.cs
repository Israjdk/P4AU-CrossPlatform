namespace P4AuLauncher;

public partial class MainForm
{
    private Panel _installView;
    private CardPanel _installCard;
    private RoundedTextBox _tbRom, _tbUpdate, _tbKeys;
    private P4Button _btnBrowseRom, _btnBrowseUpdate, _btnBrowseKeys, _btnPrepTools, _btnPrepareOnly, _btnInstallNow;
    private TextBox _installLog;
    private Label _installResult;
    private bool _installBusy;

    private Panel BuildInstallView()
    {
        _installView = new Panel { BackColor = Theme.Bg, AutoScroll = true };
        _installView.Resize += (_, _) => LayoutInstallView();

        _installCard = new CardPanel { Radius = 16 };
        _installCard.Resize += (_, _) => LayoutInstallCard();

        var title = Theme.MakeLabel("Instalar P4AU desde tu ROM, update 1.0.2 y prod.keys", 11.5f, Theme.Text, FontStyle.Bold);
        title.Location = new Point(20, 16);
        var lead = Theme.MakeLabel(
            "Se importan tu copia legal (.nsp/.xci) y la actualizacion 1.0.2, se recompila el juego y se traducen los shaders a SPIR-V. " +
            "Usa el toolchain portable incluido en dependencias_windows (Zig + CMake + Ninja + Python), sin Visual Studio. " +
            "Todo lo derivado del juego queda en private\\p4au (nunca se publica).",
            8.8f, Theme.Dim);
        lead.AutoSize = false;

        var lblRom = Theme.MakeLabel("ROM base de Switch (.nsp / .xci)", 8.6f, Theme.Dim);
        lblRom.Location = new Point(20, 78);
        _tbRom = new RoundedTextBox();
        _btnBrowseRom = new P4Button("Examinar...", ButtonKind.Secondary) { Font = Theme.F(8.4f, FontStyle.Bold), Radius = 9, Height = 36 };
        _btnBrowseRom.Click += (_, _) => BrowseRom();

        var lblUpdate = Theme.MakeLabel("Actualizacion 1.0.2 de Switch (.nsp / .xci)", 8.6f, Theme.Dim);
        lblUpdate.Location = new Point(20, 138);
        _tbUpdate = new RoundedTextBox();
        _btnBrowseUpdate = new P4Button("Examinar...", ButtonKind.Secondary) { Font = Theme.F(8.4f, FontStyle.Bold), Radius = 9, Height = 36 };
        _btnBrowseUpdate.Click += (_, _) => BrowseUpdate();

        var lblKeys = Theme.MakeLabel("Archivo prod.keys (si junto hay title.keys, se usa tambien)", 8.6f, Theme.Dim);
        lblKeys.Location = new Point(20, 198);
        _tbKeys = new RoundedTextBox();
        _btnBrowseKeys = new P4Button("Examinar...", ButtonKind.Secondary) { Font = Theme.F(8.4f, FontStyle.Bold), Radius = 9, Height = 36 };
        _btnBrowseKeys.Click += (_, _) => BrowseKeys();

        _btnPrepTools = new P4Button("Preparar herramientas", ButtonKind.Secondary) { Font = Theme.F(8.6f, FontStyle.Bold), Radius = 9, Height = 36 };
        _btnPrepTools.Click += async (_, _) => await RunSetupToolsAsync();
        _btnInstallNow = new P4Button("Instalar (preparar + compilar)", ButtonKind.Accent) { Font = Theme.F(8.6f, FontStyle.Bold), Radius = 9, Height = 36 };
        _btnInstallNow.Click += async (_, _) => await RunInstallAsync();
        _btnPrepareOnly = new P4Button("Solo preparar", ButtonKind.Secondary) { Font = Theme.F(8.6f, FontStyle.Bold), Radius = 9, Height = 36 };
        _btnPrepareOnly.Click += async (_, _) => await RunPrepareOnlyAsync();

        _installResult = Theme.MakeLabel("", 8.8f, Theme.Dim);
        _installResult.AutoSize = false;
        _installResult.AutoEllipsis = true;

        var lblLog = Theme.MakeLabel("Registro", 8.6f, Theme.Dim, FontStyle.Bold);
        lblLog.Location = new Point(20, 334);
        _installLog = Theme.MakeLogBox();

        _installCard.Controls.AddRange(new Control[]
        {
            title, lead, lblRom, _tbRom, _btnBrowseRom, lblUpdate, _tbUpdate, _btnBrowseUpdate,
            lblKeys, _tbKeys, _btnBrowseKeys, _btnPrepTools, _btnInstallNow, _btnPrepareOnly,
            _installResult, lblLog, _installLog,
        });
        LoadLogTailInto(_installLog);
        _installView.Controls.Add(_installCard);
        return _installView;
    }

    private void LayoutInstallView()
    {
        if (_installView == null) return;
        int avail = _installView.ClientSize.Width;
        if (avail < 400) avail = Math.Max(700, ClientSize.Width - 230);
        int w = Math.Min(960, Math.Max(520, avail - 56));
        int x = Math.Max(20, (avail - w) / 2);
        _installCard.SetBounds(x, 14, w, 610);
        _installView.AutoScrollMinSize = new Size(0, 14 + 610 + 14);
    }

    private void LayoutInstallCard()
    {
        if (_installCard == null) return;
        int w = _installCard.ClientSize.Width;
        int inner = Math.Max(220, w - 40);
        foreach (var c in _installCard.Controls)
        {
            if (c is Label lbl && lbl.Text.StartsWith("Instalar P4AU"))
                lbl.Location = new Point(20, 14);
            else if (c is Label l2 && l2.Text.StartsWith("Se importan tu copia legal"))
                l2.SetBounds(20, 38, inner, 38);
            else if (c is Label l3 && l3.Text.StartsWith("ROM base"))
                l3.Location = new Point(20, 78);
            else if (c is Label l3u && l3u.Text.StartsWith("Actualizacion 1.0.2"))
                l3u.Location = new Point(20, 138);
            else if (c is Label l4 && l4.Text.StartsWith("Archivo prod.keys"))
                l4.Location = new Point(20, 198);
            else if (c is Label l5 && l5.Text == "Registro")
                l5.Location = new Point(20, 310);
        }
        int browseW = 104;
        _tbRom.SetBounds(20, 94, Math.Max(150, inner - browseW - 10), 34);
        _btnBrowseRom.SetBounds(20 + Math.Max(150, inner - browseW - 10) + 10, 94, browseW, 34);
        _tbUpdate.SetBounds(20, 154, Math.Max(150, inner - browseW - 10), 34);
        _btnBrowseUpdate.SetBounds(20 + Math.Max(150, inner - browseW - 10) + 10, 154, browseW, 34);
        _tbKeys.SetBounds(20, 214, Math.Max(150, inner - browseW - 10), 34);
        _btnBrowseKeys.SetBounds(20 + Math.Max(150, inner - browseW - 10) + 10, 214, browseW, 34);

        _btnPrepTools.SetBounds(20, 262, 156, 34);
        _btnInstallNow.SetBounds(186, 262, 196, 34);
        _btnPrepareOnly.SetBounds(392, 262, 120, 34);
        _installResult.SetBounds(20, 300, inner, 20);
        _installLog.SetBounds(20, 330, inner, 260);
    }

    private void BrowseRom()
    {
        using var dlg = new OpenFileDialog
        {
            Title = "Selecciona la ROM de Persona 4 Arena Ultimax (.nsp / .xci)",
            Filter = "ROM de Switch (*.nsp;*.xci)|*.nsp;*.xci|Todos los archivos (*.*)|*.*",
            CheckFileExists = true,
            RestoreDirectory = true,
        };
        try
        {
            if (!string.IsNullOrWhiteSpace(_cfg.LastRom) && File.Exists(_cfg.LastRom))
                dlg.InitialDirectory = Path.GetDirectoryName(_cfg.LastRom);
        }
        catch { }
        if (dlg.ShowDialog(this) == DialogResult.OK)
        {
            _tbRom.Value = dlg.FileName;
            _cfg.LastRom = dlg.FileName;
            SaveConfig();
        }
    }

    private void BrowseUpdate()
    {
        using var dlg = new OpenFileDialog
        {
            Title = "Selecciona la actualizacion 1.0.2 de Persona 4 Arena Ultimax (.nsp / .xci)",
            Filter = "Actualizacion de Switch (*.nsp;*.xci)|*.nsp;*.xci|Todos los archivos (*.*)|*.*",
            CheckFileExists = true,
            RestoreDirectory = true,
        };
        try
        {
            string start = !string.IsNullOrWhiteSpace(_cfg.LastUpdate) && File.Exists(_cfg.LastUpdate)
                ? _cfg.LastUpdate : _cfg.LastRom;
            if (!string.IsNullOrWhiteSpace(start) && File.Exists(start))
                dlg.InitialDirectory = Path.GetDirectoryName(start);
        }
        catch { }
        if (dlg.ShowDialog(this) == DialogResult.OK)
        {
            _tbUpdate.Value = dlg.FileName;
            _cfg.LastUpdate = dlg.FileName;
            SaveConfig();
        }
    }

    private void BrowseKeys()
    {
        using var dlg = new OpenFileDialog
        {
            Title = "Selecciona tu archivo prod.keys",
            Filter = "Archivos de claves (*.keys;prod.keys;title.keys)|*.keys;prod.keys;title.keys|Todos los archivos (*.*)|*.*",
            CheckFileExists = true,
            RestoreDirectory = true,
        };
        try
        {
            if (!string.IsNullOrWhiteSpace(_cfg.LastKeys) && File.Exists(_cfg.LastKeys))
                dlg.InitialDirectory = Path.GetDirectoryName(_cfg.LastKeys);
        }
        catch { }
        if (dlg.ShowDialog(this) == DialogResult.OK)
        {
            _tbKeys.Value = dlg.FileName;
            _cfg.LastKeys = dlg.FileName;
            SaveConfig();
        }
    }

    private void SetInstallResult(string text, Color color)
    {
        if (_installResult == null) return;
        _installResult.Text = text ?? "";
        _installResult.ForeColor = color;
    }

    private void SetInstallBusy(bool busy)
    {
        _installBusy = busy;
        if (_btnPrepTools != null)
        {
            bool enabled = !busy && !_buildBusy;
            _btnPrepTools.Enabled = enabled;
            _btnInstallNow.Enabled = enabled;
            _btnPrepareOnly.Enabled = enabled;
            _btnBrowseRom.Enabled = enabled;
            _btnBrowseUpdate.Enabled = enabled;
            _btnBrowseKeys.Enabled = enabled;
        }
    }

    private void AppendScriptLogToBoxes(string line)
    {
        AppendLogLineUi(_installLog, line);
        AppendLogLineUi(_buildLog, line);
    }

    private bool ValidateInstallInputs(out string rom, out string update, out string keys)
    {
        rom = _tbRom.Value.Trim().Trim('"');
        update = _tbUpdate.Value.Trim().Trim('"');
        keys = _tbKeys.Value.Trim().Trim('"');
        if (rom.Length == 0)
        {
            Dialogs.Info(this, "Instalar juego", "Selecciona primero la ROM base (.nsp o .xci).", true);
            return false;
        }
        if (!File.Exists(rom))
        {
            Dialogs.Info(this, "Instalar juego", $"No encuentro la ROM:\n{rom}", true);
            return false;
        }
        if (update.Length == 0)
        {
            Dialogs.Info(this, "Instalar juego", "Selecciona la actualizacion 1.0.2 (.nsp o .xci). Es obligatoria para instalar P4AU.", true);
            return false;
        }
        if (!File.Exists(update))
        {
            Dialogs.Info(this, "Instalar juego", $"No encuentro la actualizacion 1.0.2:\n{update}", true);
            return false;
        }
        if (keys.Length == 0)
        {
            Dialogs.Info(this, "Instalar juego", "Selecciona primero tu archivo prod.keys.", true);
            return false;
        }
        if (!File.Exists(keys))
        {
            Dialogs.Info(this, "Instalar juego", $"No encuentro el archivo prod.keys:\n{keys}", true);
            return false;
        }
        _cfg.LastRom = rom;
        _cfg.LastUpdate = update;
        _cfg.LastKeys = keys;
        SaveConfig();
        return true;
    }

    private async Task<bool> RunSetupToolsInternalAsync()
    {
        if (!File.Exists(Path.Combine(_paths.ToolsDir, "setup_windows.ps1")))
        {
            string msg = "No se encontro games\\p4au\\tools\\setup_windows.ps1 en el repositorio.";
            AppendScriptLogToBoxes("ERROR: " + msg);
            SetInstallResult(msg, Theme.Red);
            Dialogs.Info(this, "Preparar herramientas", msg, true);
            return false;
        }
        SetInstallResult("Preparando herramientas (Python, Vulkan-Headers, libopus, .NET SDK, Ryubing)...", Theme.Dim);
        int rc = await ScriptRunner.RunPowerShellAsync(_paths, "setup_windows.ps1",
            "Preparando herramientas de compilacion", Array.Empty<string>(), AppendScriptLogToBoxes);
        if (rc != 0)
        {
            SetInstallResult($"Fallo al preparar herramientas (codigo {rc}). Revisa el registro.", Theme.Red);
            return false;
        }
        SetInstallResult("Herramientas preparadas.", Theme.Green);
        return true;
    }

    private async Task RunSetupToolsAsync()
    {
        if (_installBusy || _buildBusy) return;
        SetInstallBusy(true);
        try
        {
            await RunSetupToolsInternalAsync();
        }
        finally
        {
            SetInstallBusy(false);
            RefreshState();
        }
    }

    private async Task<bool> RunPrepareInternalAsync(string rom, string update, string keys)
    {
        if (!File.Exists(Path.Combine(_paths.ToolsDir, "prepare_pc.ps1")))
        {
            string msg = "No se encontro games\\p4au\\tools\\prepare_pc.ps1 en el repositorio.";
            AppendScriptLogToBoxes("ERROR: " + msg);
            SetInstallResult(msg, Theme.Red);
            Dialogs.Info(this, "Preparar juego", msg, true);
            return false;
        }
        SetInstallResult("Paso 1/2: importando ROM + update 1.0.2, recompilando y traduciendo shaders...", Theme.Dim);
        var args = new[] { "-Keys", keys, "-TitleKeys", keys, "-Rom", rom, "-Update", update };
        int rc = await ScriptRunner.RunPowerShellAsync(_paths, "prepare_pc.ps1",
            "Importando y preparando P4AU", args, AppendScriptLogToBoxes);
        if (rc != 0)
        {
            SetInstallResult($"Fallo la preparacion del juego (codigo {rc}). Revisa el registro.", Theme.Red);
            return false;
        }
        return true;
    }

    private async Task RunPrepareOnlyAsync()
    {
        if (_installBusy || _buildBusy) return;
        if (!ValidateInstallInputs(out string rom, out string update, out string keys)) return;
        SetInstallBusy(true);
        try
        {
            if (!await RunSetupToolsInternalAsync()) return;
            if (!await RunPrepareInternalAsync(rom, update, keys)) return;
            SetInstallResult("Datos del juego preparados. Ya puedes compilar o instalar.", Theme.Green);
        }
        finally
        {
            SetInstallBusy(false);
            RefreshState();
        }
    }

    private async Task RunInstallAsync()
    {
        if (_installBusy || _buildBusy) return;
        if (!ValidateInstallInputs(out string rom, out string update, out string keys)) return;
        bool go = Dialogs.Confirm(this, "Instalar P4AU",
            "Se importaran la ROM base y la actualizacion 1.0.2, se recompilara el juego y se traduciran los shaders.\n" +
            "Esto usa bastante CPU, disco (~15 GB) y puede tardar varios minutos.\n\nContinuar?");
        if (!go) return;

        SetInstallBusy(true);
        try
        {
            if (!await RunSetupToolsInternalAsync()) return;
            if (!await RunPrepareInternalAsync(rom, update, keys)) return;
            if (!File.Exists(Path.Combine(_paths.ToolsDir, "build_pc.ps1")))
            {
                string msg = "No se encontro games\\p4au\\tools\\build_pc.ps1 en el repositorio.";
                AppendScriptLogToBoxes("ERROR: " + msg);
                SetInstallResult(msg, Theme.Red);
                Dialogs.Info(this, "Compilar", msg, true);
                return;
            }
            SetInstallResult("Paso 2/2: compilando el juego...", Theme.Dim);
            int rc = await ScriptRunner.RunPowerShellAsync(_paths, "build_pc.ps1",
                "Compilando P4AU", Array.Empty<string>(), AppendScriptLogToBoxes);
            if (rc != 0)
            {
                SetInstallResult($"La compilacion fallo (codigo {rc}). Revisa el registro.", Theme.Red);
                return;
            }
            if (!File.Exists(_paths.GameExe))
            {
                SetInstallResult($"La compilacion termino pero no encuentro {_paths.GameExe}.", Theme.Red);
                return;
            }
            SetInstallResult("P4AU instalado. Ya puedes pulsar JUGAR.", Theme.Green);
        }
        finally
        {
            SetInstallBusy(false);
            RefreshState();
        }
    }

    private void RefreshInstallState(bool installed, bool prepared)
    {
        if (_installCard == null) return;
        SetInstallBusy(_installBusy);
    }
}
