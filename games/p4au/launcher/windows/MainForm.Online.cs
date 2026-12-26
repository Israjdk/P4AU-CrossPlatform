namespace P4AuLauncher;

public partial class MainForm
{
    private Panel _onlineView;
    private CardPanel _onlineServerCard, _onlineUserCard;
    private RoundedTextBox _tbServer, _tbNncs1, _tbNncs2, _tbLocalPid;
    private Label _onlineResultLabel, _onlinePidNote;
    private P4Button _btnOnlineSave, _btnOnlineProbe, _btnOnlinePanel, _btnRegenPid;
    private FlowLayoutPanel _userFlow;
    private string _userButtonsKey = "";

    private Panel BuildOnlineView()
    {
        _onlineView = new Panel { BackColor = Theme.Bg, AutoScroll = true };
        _onlineView.Resize += (_, _) => LayoutOnlineView();

        _onlineServerCard = new CardPanel { Radius = 16 };
        _onlineServerCard.Resize += (_, _) => LayoutOnlineServerCard();
        var sTitle = Theme.MakeLabel("Conexion al servidor privado", 11.5f, Theme.Text, FontStyle.Bold);
        sTitle.Location = new Point(20, 16);
        var sLead = Theme.MakeLabel(
            "Direcciones que el launcher exporta como NX_NET_DNS. El NAT check usa UDP 10025 en ambos NNCS.",
            8.8f, Theme.Dim);
        sLead.Location = new Point(20, 41);
        var lblServer = Theme.MakeLabel("Servidor NEX", 8.6f, Theme.Dim);
        lblServer.Location = new Point(20, 72);
        _tbServer = new RoundedTextBox();
        var lblN1 = Theme.MakeLabel("NNCS 1 (NAT check)", 8.6f, Theme.Dim);
        var lblN2 = Theme.MakeLabel("NNCS 2 (NAT check)", 8.6f, Theme.Dim);
        _tbNncs1 = new RoundedTextBox();
        _tbNncs2 = new RoundedTextBox();
        _btnOnlineSave = new P4Button("Guardar configuracion", ButtonKind.Accent) { Font = Theme.F(8.6f, FontStyle.Bold), Radius = 9, Height = 34 };
        _btnOnlineSave.Click += (_, _) => SaveOnlineSettings();
        _btnOnlineProbe = new P4Button("Probar conexion", ButtonKind.Secondary) { Font = Theme.F(8.6f, FontStyle.Bold), Radius = 9, Height = 34 };
        _btnOnlineProbe.Click += async (_, _) => await RunProbeAsync();
        _btnOnlinePanel = new P4Button("Abrir panel", ButtonKind.Secondary) { Font = Theme.F(8.6f, FontStyle.Bold), Radius = 9, Height = 34 };
        _btnOnlinePanel.Click += (_, _) => OpenPanel();
        _onlineResultLabel = Theme.MakeLabel("", 8.0f, Theme.Dim);
        _onlineResultLabel.AutoSize = false;

        _onlineServerCard.Controls.AddRange(new Control[]
        {
            sTitle, sLead, lblServer, _tbServer, lblN1, lblN2, _tbNncs1, _tbNncs2,
            _btnOnlineSave, _btnOnlineProbe, _btnOnlinePanel, _onlineResultLabel,
        });

        _onlineUserCard = new CardPanel { Radius = 16 };
        _onlineUserCard.Resize += (_, _) => LayoutOnlineUserCard();
        var uTitle = Theme.MakeLabel("Usuario local y PID generico", 11.5f, Theme.Text, FontStyle.Bold);
        uTitle.Location = new Point(20, 16);
        var uLead = Theme.MakeLabel(
            "Cada jugador en red debe usar un usuario distinto. El PID evita expulsarse entre equipos.",
            8.8f, Theme.Dim);
        uLead.Location = new Point(20, 41);
        _userFlow = new FlowLayoutPanel
        {
            BackColor = Color.Transparent,
            WrapContents = true,
            AutoScroll = false,
            Margin = Padding.Empty,
            Padding = Padding.Empty,
        };
        var lblPid = Theme.MakeLabel("PID local (generico de 62 bits)", 8.6f, Theme.Dim);
        lblPid.Location = new Point(20, 146);
        _tbLocalPid = new RoundedTextBox { ReadOnlyValue = true };
        _btnRegenPid = new P4Button("Regenerar PID", ButtonKind.Danger) { Font = Theme.F(8.6f, FontStyle.Bold), Radius = 9, Height = 36 };
        _btnRegenPid.Click += (_, _) => RegeneratePid();
        _onlinePidNote = Theme.MakeLabel("", 8.3f, Theme.Dim);
        _onlinePidNote.AutoSize = false;
        _onlinePidNote.AutoEllipsis = true;
        _onlineUserCard.Controls.AddRange(new Control[]
        {
            uTitle, uLead, _userFlow, lblPid, _tbLocalPid, _btnRegenPid, _onlinePidNote,
        });

        _onlineView.Controls.AddRange(new Control[] { _onlineServerCard, _onlineUserCard });
        return _onlineView;
    }

    private void LayoutOnlineView()
    {
        if (_onlineView == null) return;
        int avail = _onlineView.ClientSize.Width;
        if (avail < 400) avail = Math.Max(700, ClientSize.Width - 230);
        int w = Math.Min(960, Math.Max(520, avail - 56));
        int x = Math.Max(20, (avail - w) / 2);
        _onlineServerCard.SetBounds(x, 14, w, 330);
        _onlineUserCard.SetBounds(x, 14 + 330 + 12, w, 228);
        _onlineView.AutoScrollMinSize = new Size(0, 14 + 330 + 12 + 228 + 10);
    }

    private void LayoutOnlineServerCard()
    {
        if (_onlineServerCard == null) return;
        int w = _onlineServerCard.ClientSize.Width;
        int inner = Math.Max(200, w - 40);
        int col = (inner - 16) / 2;
        int x2 = 20 + col + 16;
        _tbServer.SetBounds(20, 82, inner, 34);
        _tbNncs1.SetBounds(20, 144, col, 34);
        _tbNncs2.SetBounds(x2, 144, col, 34);
        _btnOnlineSave.SetBounds(20, 190, 160, 34);
        _btnOnlineProbe.SetBounds(190, 190, 140, 34);
        _btnOnlinePanel.SetBounds(340, 190, 104, 34);
        _onlineResultLabel.SetBounds(20, 232, inner, 88);
        foreach (var c in _onlineServerCard.Controls)
        {
            if (c is Label lbl && lbl.Text == "Conexion al servidor privado")
                lbl.Location = new Point(20, 14);
            else if (c is Label l2 && l2.Text.StartsWith("Direcciones que el launcher"))
                l2.Location = new Point(20, 38);
            else if (c is Label ls && ls.Text == "Servidor NEX")
                ls.Location = new Point(20, 64);
            else if (c is Label l3 && l3.Text.StartsWith("NNCS 1"))
                l3.Location = new Point(20, 126);
            else if (c is Label l4 && l4.Text.StartsWith("NNCS 2"))
                l4.Location = new Point(x2, 126);
        }
    }

    private void LayoutOnlineUserCard()
    {
        if (_onlineUserCard == null) return;
        int w = _onlineUserCard.ClientSize.Width;
        int inner = Math.Max(200, w - 40);
        foreach (var c in _onlineUserCard.Controls)
        {
            if (c is Label lbl && lbl.Text == "Usuario local y PID generico")
                lbl.Location = new Point(20, 14);
            else if (c is Label l2 && l2.Text.StartsWith("Cada jugador en red"))
                l2.Location = new Point(20, 38);
            else if (c is Label lp && lp.Text.StartsWith("PID local"))
                lp.Location = new Point(20, 132);
        }
        _userFlow.SetBounds(20, 62, inner, 64);
        _tbLocalPid.SetBounds(20, 150, Math.Max(180, inner - 142), 34);
        _btnRegenPid.SetBounds(20 + Math.Max(180, inner - 142) + 10, 150, 132, 34);
        _onlinePidNote.SetBounds(20, 194, inner, 26);
    }

    private void RebuildUserButtons()
    {
        if (_userFlow == null) return;
        _users = UserInfo.ReadUsers(_paths);
        string key = string.Join("\u001f", _users);
        if (key == _userButtonsKey && _userFlow.Controls.Count > 0)
        {
            UpdateUserButtonStyles();
            return;
        }
        _userButtonsKey = key;
        _userFlow.SuspendLayout();
        while (_userFlow.Controls.Count > 0)
        {
            var child = _userFlow.Controls[0];
            _userFlow.Controls.RemoveAt(0);
            child.Dispose();
        }
        if (_users.Count == 0)
        {
            _userFlow.Controls.Add(new P4Button("Por defecto", ButtonKind.Ghost)
            {
                Font = Theme.F(8.5f, FontStyle.Bold),
                Radius = 10,
                Height = 30,
                Width = 110,
                Margin = new Padding(0, 0, 8, 6),
                Enabled = false,
                Tag = 0,
            });
        }
        else
        {
            for (int i = 0; i < _users.Count; i++)
            {
                int captured = i;
                string name = _users[i];
                int textW = TextRenderer.MeasureText(name, Theme.F(8.5f, FontStyle.Bold)).Width;
                var btn = new P4Button(name, ButtonKind.Ghost)
                {
                    Font = Theme.F(8.5f, FontStyle.Bold),
                    Radius = 10,
                    Height = 30,
                    Width = Math.Max(84, textW + 30),
                    Margin = new Padding(0, 0, 8, 6),
                    Tag = i,
                };
                btn.Click += (_, _) =>
                {
                    _cfg.UserIndex = captured;
                    SaveConfig();
                    RefreshState();
                };
                _userFlow.Controls.Add(btn);
            }
        }
        _userFlow.ResumeLayout();
        UpdateUserButtonStyles();
    }

    private void UpdateUserButtonStyles()
    {
        if (_userFlow == null) return;
        var (idx, _) = UserInfo.Selected(_users, _cfg);
        foreach (Control c in _userFlow.Controls)
        {
            if (c is P4Button b && b.Tag is int i)
            {
                if (b.Enabled)
                    b.Kind = i == idx ? ButtonKind.Accent : ButtonKind.Ghost;
            }
        }
    }

    private void RegeneratePid()
    {
        if (!Dialogs.Confirm(this, "Regenerar PID",
                "Se generara un PID local nuevo. Si estas conectado con este PID en otra sesion, " +
                "dejara de coincidir. Quieres continuar?"))
            return;
        ConfigStore.EnsureLocalPid(_cfg, force: true);
        SaveConfig();
        _tbLocalPid.Value = _cfg.LocalPid;
        RefreshState();
        SetOnlineResult("PID local regenerado.", Theme.Green);
    }

    private void SetOnlineResult(string text, Color color)
    {
        if (_onlineResultLabel == null) return;
        _onlineResultLabel.Text = text ?? "";
        _onlineResultLabel.ForeColor = color;
    }

    private void RefreshOnlineState(int idx, string nick, string localPid, string effectivePid, string accountText)
    {
        if (_tbLocalPid == null) return;
        _tbLocalPid.Value = localPid;
        _onlinePidNote.Text = $"PID efectivo al jugar: {effectivePid}  -  Cuenta: {accountText}";
        RebuildUserButtons();
    }
}
