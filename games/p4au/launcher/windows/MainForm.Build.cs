namespace P4AuLauncher;

public partial class MainForm
{
    private Panel _buildView;
    private CardPanel _buildCard;
    private Label _buildStatus, _buildResult;
    private TextBox _buildLog;
    private P4Button _btnBuildNow;
    private bool _buildBusy;

    private Panel BuildBuildView()
    {
        _buildView = new Panel { BackColor = Theme.Bg, AutoScroll = true };
        _buildView.Resize += (_, _) => LayoutBuildView();

        _buildCard = new CardPanel { Radius = 16 };
        _buildCard.Resize += (_, _) => LayoutBuildCard();

        var title = Theme.MakeLabel("Compilar P4AU", 11.5f, Theme.Text, FontStyle.Bold);
        title.Location = new Point(20, 16);
        var lead = Theme.MakeLabel(
            "Recompila el runtime y el codigo generado del juego con los cambios actuales. " +
            "El resultado queda en private\\p4au\\build\\p4au.exe.",
            8.8f, Theme.Dim);
        lead.AutoSize = false;

        _buildStatus = Theme.MakeLabel("", 8.8f, Theme.Dim);
        _buildStatus.AutoSize = false;
        _buildStatus.AutoEllipsis = true;

        _btnBuildNow = new P4Button("Compilar ahora", ButtonKind.Accent) { Font = Theme.F(9.2f, FontStyle.Bold), Radius = 10, Height = 38 };
        _btnBuildNow.Click += async (_, _) => await RunBuildAsync();

        var lblLog = Theme.MakeLabel("Registro", 8.6f, Theme.Dim, FontStyle.Bold);
        lblLog.Location = new Point(20, 134);
        _buildLog = Theme.MakeLogBox();
        _buildResult = Theme.MakeLabel("", 8.8f, Theme.Dim);
        _buildResult.AutoSize = false;
        _buildResult.AutoEllipsis = true;

        _buildCard.Controls.AddRange(new Control[]
        {
            title, lead, _buildStatus, _btnBuildNow, lblLog, _buildLog, _buildResult,
        });
        LoadLogTailInto(_buildLog);
        _buildView.Controls.Add(_buildCard);
        return _buildView;
    }

    private void LayoutBuildView()
    {
        if (_buildView == null) return;
        int avail = _buildView.ClientSize.Width;
        if (avail < 400) avail = Math.Max(700, ClientSize.Width - 230);
        int w = Math.Min(960, Math.Max(520, avail - 56));
        int x = Math.Max(20, (avail - w) / 2);
        _buildCard.SetBounds(x, 22, w, 560);
        _buildView.AutoScrollMinSize = new Size(0, 22 + 560 + 22);
    }

    private void LayoutBuildCard()
    {
        if (_buildCard == null) return;
        int w = _buildCard.ClientSize.Width;
        int inner = Math.Max(220, w - 40);
        foreach (var c in _buildCard.Controls)
        {
            if (c is Label lbl && lbl.Text.StartsWith("Recompila el runtime"))
                lbl.SetBounds(20, 40, inner, 36);
        }
        _buildStatus.SetBounds(20, 86, Math.Max(120, inner - 176), 36);
        _btnBuildNow.SetBounds(20 + inner - 160, 82, 160, 38);
        _buildLog.SetBounds(20, 154, inner, 330);
        _buildResult.SetBounds(20, 492, inner, 26);
    }

    private void SetBuildResult(string text, Color color)
    {
        if (_buildResult == null) return;
        _buildResult.Text = text ?? "";
        _buildResult.ForeColor = color;
    }

    private void SetBuildBusy(bool busy)
    {
        _buildBusy = busy;
        if (_btnBuildNow != null)
            _btnBuildNow.Enabled = !busy && !_installBusy;
    }

    private async Task RunBuildAsync()
    {
        if (_buildBusy || _installBusy) return;
        if (!Directory.Exists(_paths.GenMain))
        {
            bool go = Dialogs.Confirm(this, "Compilar P4AU",
                "Todavia no estan preparados los datos del juego (private\\p4au\\gen\\main).\n\n" +
                "Quieres ir a la pestana Instalar para importar tu ROM y prod.keys?");
            if (go) ShowView("install");
            return;
        }
        string script = Path.Combine(_paths.ToolsDir, "build_pc.ps1");
        if (!File.Exists(script))
        {
            string msg = "No se encontro games\\p4au\\tools\\build_pc.ps1 en el repositorio.";
            AppendScriptLogToBoxes("ERROR: " + msg);
            Dialogs.Info(this, "Compilar", msg, true);
            return;
        }

        SetBuildBusy(true);
        SetBuildResult("Compilando P4AU...", Theme.Dim);
        try
        {
            int rc = await ScriptRunner.RunPowerShellAsync(_paths, "build_pc.ps1",
                "Compilando P4AU", Array.Empty<string>(), AppendScriptLogToBoxes);
            if (rc == 0 && File.Exists(_paths.GameExe))
                SetBuildResult("Compilacion terminada. Ya puedes jugar.", Theme.Green);
            else if (rc == 0)
                SetBuildResult($"La compilacion termino pero no encuentro {_paths.GameExe}.", Theme.Red);
            else
                SetBuildResult($"La compilacion fallo (codigo {rc}). Revisa el registro.", Theme.Red);
        }
        finally
        {
            SetBuildBusy(false);
            RefreshState();
        }
    }

    private void RefreshBuildState(bool installed, bool prepared)
    {
        if (_buildCard == null) return;
        _buildStatus.Text = $"Datos preparados: {(prepared ? "si" : "no")}\n" +
                            $"Ejecutable: {(installed ? "instalado" : "no instalado")}";
        SetBuildBusy(_buildBusy);
        SetInstallBusy(_installBusy);
    }
}
