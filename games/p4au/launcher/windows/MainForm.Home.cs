namespace P4AuLauncher;

public partial class MainForm
{
    private Panel _homeView;
    private CardPanel _heroCard;
    private Label _heroEyebrow, _heroTitle, _heroText, _heroStatusLabel;
    private P4Button _btnPlay, _btnHeroInstall;
    private PillLabel _heroPill;

    private CardPanel _homeServerCard, _homeIdentityCard, _homeGameCard, _homeDiagCard;
    private Label _homeServerVal, _homeNncsVal, _homeMotdVal;
    private Label _homeUserVal, _homePidVal, _homeAccountVal;
    private Label _homeProbeResult, _homeGameInfo;
    private P4Button _btnHomeProbe, _btnHomeConfig, _btnHomePanel;
    private P4Button _btnHomeUser, _btnHomeAccount;
    private P4Button _btnHomeInstall, _btnHomeBuild, _btnHomeLog, _btnHomePanel2;

    private Panel BuildHomeView()
    {
        _homeView = new Panel { BackColor = Theme.Bg, AutoScroll = true };
        _homeView.Resize += (_, _) => LayoutHomeView();

        _heroCard = new CardPanel
        {
            Radius = 18,
            TopColor = Color.FromArgb(28, 28, 50),
            BottomColor = Color.FromArgb(17, 17, 31),
            BorderColor = Theme.Line,
            HeroImage = _heroImage,
        };
        _heroCard.Resize += (_, _) => LayoutHeroCard();

        _heroEyebrow = Theme.MakeLabel("PERSONA 4 ARENA ULTIMAX  //  ONLINE PRIVADO", 8.5f, Theme.Accent, FontStyle.Bold);
        _heroTitle = Theme.MakeLabel("Listo para la pelea.", 26f, Theme.Text, FontStyle.Bold);
        _heroText = Theme.MakeLabel("", 10f, Color.FromArgb(185, 185, 210));
        _heroText.AutoSize = false;
        _btnPlay = new P4Button("JUGAR", ButtonKind.Accent)
        {
            Font = Theme.F(13.5f, FontStyle.Bold),
            Radius = 12,
        };
        _btnPlay.Click += async (_, _) =>
        {
            if (_cfg.Account != null && _cfg.Account.Remember &&
                (string.IsNullOrEmpty(_cfg.Account.Token) || string.IsNullOrEmpty(_cfg.Account.Pid)))
                await AutoLoginIfRememberedAsync();
            LaunchGame();
        };
        _btnHeroInstall = new P4Button("Instalar juego", ButtonKind.Secondary)
        {
            Font = Theme.F(9.5f, FontStyle.Bold),
            Radius = 10,
        };
        _btnHeroInstall.Click += (_, _) => ShowView("install");
        _heroPill = new PillLabel();
        _heroPill.SetText("Comprobando...", PillTone.Neutral);
        _heroStatusLabel = Theme.MakeLabel("", 8.5f, Theme.Dim);
        _heroStatusLabel.AutoSize = false;
        _heroStatusLabel.AutoEllipsis = true;

        _heroCard.Controls.AddRange(new Control[]
        {
            _heroEyebrow, _heroTitle, _heroText, _btnPlay, _btnHeroInstall, _heroPill, _heroStatusLabel,
        });

        // Server card
        _homeServerCard = new CardPanel { Radius = 16 };
        _homeServerCard.Resize += (_, _) => LayoutHomeServerCard();
        var sTitleLabel = Theme.MakeLabel("Servidor privado", 11.5f, Theme.Text, FontStyle.Bold);
        sTitleLabel.Location = new Point(20, 16);
        _homeServerCard.Controls.Add(sTitleLabel);
        var sLead = Theme.MakeLabel("Conexion NEX y NAT check del juego.", 8.8f, Theme.Dim);
        sLead.Location = new Point(20, 41);
        _homeServerCard.Controls.Add(sLead);

        var k1 = Theme.MakeLabel("Servidor NEX", 8.8f, Theme.Dim);
        k1.Location = new Point(20, 74);
        var k2 = Theme.MakeLabel("NNCS 1 / NNCS 2", 8.8f, Theme.Dim);
        k2.Location = new Point(20, 102);
        var k3 = Theme.MakeLabel("Mensaje del servidor", 8.8f, Theme.Dim);
        k3.Location = new Point(20, 130);
        _homeServerVal = Theme.MakeLabel("", 8.8f, Theme.Text, FontStyle.Regular, mono: true);
        _homeServerVal.AutoSize = false;
        _homeServerVal.TextAlign = ContentAlignment.MiddleRight;
        _homeServerVal.AutoEllipsis = true;
        _homeNncsVal = Theme.MakeLabel("", 7.9f, Theme.Text, FontStyle.Regular, mono: true);
        _homeNncsVal.AutoSize = false;
        _homeNncsVal.TextAlign = ContentAlignment.MiddleRight;
        _homeNncsVal.AutoEllipsis = true;
        _homeMotdVal = Theme.MakeLabel("Sin datos todavia", 8.6f, Theme.Text);
        _homeMotdVal.AutoSize = false;
        _homeMotdVal.TextAlign = ContentAlignment.TopLeft;
        _homeMotdVal.AutoEllipsis = true;

        _btnHomeProbe = new P4Button("Probar conexion", ButtonKind.Accent) { Font = Theme.F(8.4f, FontStyle.Bold), Radius = 9, Height = 32 };
        _btnHomeProbe.Click += async (_, _) => await RunProbeAsync();
        _btnHomeConfig = new P4Button("Configurar", ButtonKind.Secondary) { Font = Theme.F(8.4f, FontStyle.Bold), Radius = 9, Height = 32 };
        _btnHomeConfig.Click += (_, _) => ShowView("online");
        _btnHomePanel = new P4Button("Abrir panel", ButtonKind.Secondary) { Font = Theme.F(8.4f, FontStyle.Bold), Radius = 9, Height = 32 };
        _btnHomePanel.Click += (_, _) => OpenPanel();
        _homeProbeResult = Theme.MakeLabel("", 8.2f, Theme.Dim);
        _homeProbeResult.AutoSize = false;
        _homeProbeResult.AutoEllipsis = true;

        _homeServerCard.Controls.AddRange(new Control[]
        {
            k1, k2, k3, _homeServerVal, _homeNncsVal, _homeMotdVal,
            _btnHomeProbe, _btnHomeConfig, _btnHomePanel, _homeProbeResult,
        });

        // Identity card
        _homeIdentityCard = new CardPanel { Radius = 16 };
        _homeIdentityCard.Resize += (_, _) => LayoutHomeIdentityCard();
        var iTitle = Theme.MakeLabel("Identidad de jugador", 11.5f, Theme.Text, FontStyle.Bold);
        iTitle.Location = new Point(20, 16);
        var iLead = Theme.MakeLabel("Cada dispositivo usa un PID generico distinto.", 8.8f, Theme.Dim);
        iLead.Location = new Point(20, 41);
        var ik1 = Theme.MakeLabel("Usuario local", 8.8f, Theme.Dim);
        ik1.Location = new Point(20, 74);
        var ik2 = Theme.MakeLabel("PID en uso", 8.8f, Theme.Dim);
        ik2.Location = new Point(20, 102);
        var ik3 = Theme.MakeLabel("Cuenta del servidor", 8.8f, Theme.Dim);
        ik3.Location = new Point(20, 130);
        _homeUserVal = Theme.MakeLabel("", 8.8f, Theme.Text);
        _homeUserVal.AutoSize = false;
        _homeUserVal.TextAlign = ContentAlignment.MiddleRight;
        _homeUserVal.AutoEllipsis = true;
        _homePidVal = Theme.MakeLabel("", 8.2f, Theme.Text, FontStyle.Regular, mono: true);
        _homePidVal.AutoSize = false;
        _homePidVal.TextAlign = ContentAlignment.MiddleRight;
        _homePidVal.AutoEllipsis = true;
        _homeAccountVal = Theme.MakeLabel("", 8.8f, Theme.Text);
        _homeAccountVal.AutoSize = false;
        _homeAccountVal.TextAlign = ContentAlignment.MiddleRight;
        _homeAccountVal.AutoEllipsis = true;
        _btnHomeUser = new P4Button("Cambiar usuario / PID", ButtonKind.Secondary) { Font = Theme.F(8.4f, FontStyle.Bold), Radius = 9, Height = 32 };
        _btnHomeUser.Click += (_, _) => ShowView("online");
        _btnHomeAccount = new P4Button("Cuenta", ButtonKind.Secondary) { Font = Theme.F(8.4f, FontStyle.Bold), Radius = 9, Height = 32 };
        _btnHomeAccount.Click += (_, _) => ShowView("account");
        _homeIdentityCard.Controls.AddRange(new Control[]
        {
            iTitle, iLead, ik1, ik2, ik3, _homeUserVal, _homePidVal, _homeAccountVal,
            _btnHomeUser, _btnHomeAccount,
        });

        // Game/compat card
        _homeGameCard = new CardPanel { Radius = 16 };
        _homeGameCard.Resize += (_, _) => LayoutHomeBottomCards();
        var gTitle = Theme.MakeLabel("Juego y compilacion", 11.5f, Theme.Text, FontStyle.Bold);
        gTitle.Location = new Point(20, 14);
        _homeGameInfo = Theme.MakeLabel("", 8.8f, Theme.Dim);
        _homeGameInfo.AutoSize = false;
        _homeGameInfo.AutoEllipsis = true;
        _homeGameInfo.Location = new Point(20, 38);
        _btnHomeInstall = new P4Button("Instalar / Reinstalar", ButtonKind.Secondary) { Font = Theme.F(8.2f, FontStyle.Bold), Radius = 9, Height = 32 };
        _btnHomeInstall.Click += (_, _) => ShowView("install");
        _btnHomeBuild = new P4Button("Compilar de nuevo", ButtonKind.Secondary) { Font = Theme.F(8.2f, FontStyle.Bold), Radius = 9, Height = 32 };
        _btnHomeBuild.Click += (_, _) => ShowView("build");
        _homeGameCard.Controls.AddRange(new Control[] { gTitle, _homeGameInfo, _btnHomeInstall, _btnHomeBuild });

        // Diagnostics card
        _homeDiagCard = new CardPanel { Radius = 16 };
        _homeDiagCard.Resize += (_, _) => LayoutHomeBottomCards();
        var dTitle = Theme.MakeLabel("Diagnostico", 11.5f, Theme.Text, FontStyle.Bold);
        dTitle.Location = new Point(20, 14);
        var dLead = Theme.MakeLabel("Revisa el registro de instalacion o abre el panel del servidor.", 8.8f, Theme.Dim);
        dLead.AutoSize = false;
        dLead.AutoEllipsis = true;
        dLead.Location = new Point(20, 38);
        _btnHomeLog = new P4Button("Ver registro", ButtonKind.Secondary) { Font = Theme.F(8.2f, FontStyle.Bold), Radius = 9, Height = 32 };
        _btnHomeLog.Click += (_, _) => ShowLogDialog();
        _btnHomePanel2 = new P4Button("Panel web", ButtonKind.Secondary) { Font = Theme.F(8.2f, FontStyle.Bold), Radius = 9, Height = 32 };
        _btnHomePanel2.Click += (_, _) => OpenPanel();
        _homeDiagCard.Controls.AddRange(new Control[] { dTitle, dLead, _btnHomeLog, _btnHomePanel2 });

        _homeView.Controls.AddRange(new Control[]
        {
            _heroCard, _homeServerCard, _homeIdentityCard, _homeGameCard, _homeDiagCard,
        });
        return _homeView;
    }

    private void LayoutHomeView()
    {
        if (_homeView == null) return;
        int avail = _homeView.ClientSize.Width;
        if (avail < 400) avail = Math.Max(700, ClientSize.Width - 230);
        int w = Math.Min(960, Math.Max(520, avail - 56));
        int x = Math.Max(20, (avail - w) / 2);
        int y = 16;
        _heroCard.SetBounds(x, y, w, 200);
        y += 200 + 12;
        const int gap = 16;
        int cw = (w - gap) / 2;
        _homeServerCard.SetBounds(x, y, cw, 236);
        _homeIdentityCard.SetBounds(x + cw + gap, y, w - cw - gap, 236);
        y += 236 + 12;
        _homeGameCard.SetBounds(x, y, cw, 120);
        _homeDiagCard.SetBounds(x + cw + gap, y, w - cw - gap, 120);
        y += 120 + 8;
        _homeView.AutoScrollMinSize = new Size(0, y);
    }

    private void LayoutHeroCard()
    {
        if (_heroCard == null) return;
        int cw = _heroCard.ClientSize.Width;
        int ch = _heroCard.ClientSize.Height;
        _heroEyebrow.Location = new Point(26, 16);
        _heroTitle.Location = new Point(26, 34);
        int textW = Math.Clamp(cw - 260, 300, 560);
        _heroText.SetBounds(26, 86, textW, 40);
        _btnPlay.SetBounds(26, ch - 68, 150, 44);
        _btnHeroInstall.SetBounds(188, ch - 62, 130, 36);
        _heroPill.Location = new Point(332, ch - 57);
        _heroStatusLabel.SetBounds(26, ch - 20, cw - 52, 16);
    }

    private void LayoutHomeServerCard()
    {
        if (_homeServerCard == null) return;
        int w = _homeServerCard.ClientSize.Width;
        int valueX = 122;
        int valueW = Math.Max(40, w - valueX - 20);
        foreach (var c in _homeServerCard.Controls)
        {
            if (c is Label lbl && lbl.Text == "Servidor privado") lbl.Location = new Point(20, 14);
            else if (c is Label l2 && l2.Text.StartsWith("Conexion NEX")) l2.Location = new Point(20, 38);
            else if (c is Label k1 && k1.Text == "Servidor NEX") k1.Location = new Point(20, 68);
            else if (c is Label k2 && k2.Text == "NNCS 1 / NNCS 2") k2.Location = new Point(20, 94);
            else if (c is Label k3 && k3.Text == "Mensaje del servidor") k3.Location = new Point(20, 120);
        }
        _homeServerVal.SetBounds(valueX, 65, valueW, 20);
        _homeNncsVal.SetBounds(valueX, 91, valueW, 20);
        _homeMotdVal.SetBounds(20, 134, Math.Max(40, w - 40), 24);

        int avail = Math.Max(180, w - 40);
        int w1 = Math.Clamp((int)(avail * 0.40), 98, 170);
        int w2 = Math.Clamp((int)(avail * 0.28), 72, 110);
        int w3 = Math.Max(68, avail - w1 - w2 - 12);
        int y = 162;
        _btnHomeProbe.SetBounds(20, y, w1, 30);
        _btnHomeConfig.SetBounds(20 + w1 + 6, y, w2, 30);
        _btnHomePanel.SetBounds(20 + w1 + 6 + w2 + 6, y, w3, 30);
        _homeProbeResult.SetBounds(20, 198, Math.Max(40, w - 40), 24);
    }

    private void LayoutHomeIdentityCard()
    {
        if (_homeIdentityCard == null) return;
        int w = _homeIdentityCard.ClientSize.Width;
        int valueX = 132;
        int valueW = Math.Max(40, w - valueX - 20);
        foreach (var c in _homeIdentityCard.Controls)
        {
            if (c is Label lbl && lbl.Text == "Identidad de jugador") lbl.Location = new Point(20, 14);
            else if (c is Label l2 && l2.Text.StartsWith("Cada dispositivo")) l2.Location = new Point(20, 38);
            else if (c is Label k1 && k1.Text == "Usuario local") k1.Location = new Point(20, 68);
            else if (c is Label k2 && k2.Text == "PID en uso") k2.Location = new Point(20, 94);
            else if (c is Label k3 && k3.Text == "Cuenta del servidor") k3.Location = new Point(20, 120);
        }
        _homeUserVal.SetBounds(valueX, 65, valueW, 20);
        _homePidVal.SetBounds(valueX, 91, valueW, 20);
        _homeAccountVal.SetBounds(valueX, 117, valueW, 20);
        int avail = Math.Max(180, w - 40);
        int w2 = 92;
        int w1 = Math.Max(120, avail - w2 - 8);
        int y = 162;
        _btnHomeUser.SetBounds(20, y, w1, 30);
        _btnHomeAccount.SetBounds(20 + w1 + 8, y, w2, 30);
    }

    private void LayoutHomeBottomCards()
    {
        if (_homeGameCard == null || _homeDiagCard == null) return;
        int gw = _homeGameCard.ClientSize.Width;
        int gAvail = Math.Max(160, gw - 40);
        int gw2 = (gAvail - 8) / 2;
        foreach (var c in _homeGameCard.Controls)
            if (c is Label lbl && lbl.Text == "Juego y compilacion") lbl.Location = new Point(20, 12);
        _homeGameInfo.SetBounds(20, 32, Math.Max(40, gw - 40), 30);
        _btnHomeInstall.SetBounds(20, 76, gw2, 32);
        _btnHomeBuild.SetBounds(20 + gw2 + 8, 76, gAvail - gw2 - 8, 32);

        foreach (var c in _homeDiagCard.Controls)
        {
            if (c is Label lbl && lbl.Text == "Diagnostico") lbl.Location = new Point(20, 12);
            else if (c is Label l2 && l2.Text.StartsWith("Revisa el registro"))
                l2.SetBounds(20, 32, Math.Max(40, _homeDiagCard.ClientSize.Width - 40), 30);
        }
        int dw = _homeDiagCard.ClientSize.Width;
        int dAvail = Math.Max(160, dw - 40);
        int dw2 = (dAvail - 8) / 2;
        _btnHomeLog.SetBounds(20, 76, dw2, 32);
        _btnHomePanel2.SetBounds(20 + dw2 + 8, 76, dAvail - dw2 - 8, 32);
    }

    private void RefreshHomeState(bool installed, bool prepared, string nick, string localPid,
        string effectivePid, string accountText)
    {
        if (_heroTitle == null) return;
        _heroTitle.Text = installed ? "Listo para la pelea." : "Instala P4AU y pelea.";
        _heroText.Text = installed
            ? "Conecta con el servidor NEX privado y entra al menu RED para jugar en linea."
            : "Importa tu ROM y prod.keys desde la pestana Instalar para preparar y compilar el juego.";
        _heroPill.SetText(installed ? "Juego instalado" : "Juego no instalado",
            installed ? PillTone.Good : PillTone.Warn);
        LayoutHeroCard();

        _homeServerVal.Text = _cfg.Server;
        _homeNncsVal.Text = string.Equals(_cfg.Nncs1, _cfg.Nncs2, StringComparison.OrdinalIgnoreCase)
            ? _cfg.Nncs1 + "  (1 y 2)"
            : $"{_cfg.Nncs1} / {_cfg.Nncs2}";
        if (!string.Equals(_cfg.Nncs1, _cfg.Nncs2, StringComparison.OrdinalIgnoreCase))
            _homeNncsVal.Font = Theme.Mono(7.0f);
        else
            _homeNncsVal.Font = Theme.Mono(7.9f);
        _homeMotdVal.Text = string.IsNullOrWhiteSpace(_cfg.LastMotd) ? "Sin datos todavia" : _cfg.LastMotd;
        _homeUserVal.Text = nick;
        _homePidVal.Text = effectivePid;
        _homeAccountVal.Text = accountText;

        string exeDisplay = _paths.GameExe;
        try { exeDisplay = Path.GetRelativePath(_paths.Root, _paths.GameExe); } catch { }
        _homeGameInfo.Text = (installed ? "Instalado en " + exeDisplay : "No instalado. Usa Instalar / Reinstalar.") +
                             (prepared ? "  -  Datos preparados." : "  -  Datos sin preparar.");
    }
}
