namespace P4AuLauncher;

public partial class MainForm
{
    private Panel _accountView;
    private CardPanel _accountCard;
    private Label _accStatusTitle, _accStatusDetail, _accResult, _accNickHint;
    private RoundedTextBox _tbAccUser, _tbAccPass, _tbAccNick;
    private P4Button _btnAccLogin, _btnAccRegister, _btnAccLogout, _btnAccCheck;

    private Panel BuildAccountView()
    {
        _accountView = new Panel { BackColor = Theme.Bg, AutoScroll = true };
        _accountView.Resize += (_, _) => LayoutAccountView();

        _accountCard = new CardPanel { Radius = 16 };
        _accountCard.Resize += (_, _) => LayoutAccountCard();

        var title = Theme.MakeLabel("Cuenta del servidor", 11.5f, Theme.Text, FontStyle.Bold);
        title.Location = new Point(20, 16);
        var lead = Theme.MakeLabel(
            "Opcional para jugar online. Con cuenta se usa un PID aleatorio estable y se guardan rankings. " +
            "La contrasena nunca se guarda en el launcher; solo el token de sesion.",
            8.8f, Theme.Dim);
        lead.AutoSize = false;
        lead.Location = new Point(20, 40);

        _accStatusTitle = Theme.MakeLabel("Sesion no iniciada", 12f, Theme.Text, FontStyle.Bold);
        _accStatusTitle.Location = new Point(20, 86);
        _accStatusDetail = Theme.MakeLabel("", 8.8f, Theme.Dim);
        _accStatusDetail.AutoSize = false;

        _btnAccCheck = new P4Button("Comprobar sesion", ButtonKind.Secondary) { Font = Theme.F(8.4f, FontStyle.Bold), Radius = 9, Height = 32 };
        _btnAccCheck.Click += async (_, _) => await AccountCheckAsync();
        _btnAccLogout = new P4Button("Cerrar sesion / olvidar cuenta", ButtonKind.Danger) { Font = Theme.F(8.4f, FontStyle.Bold), Radius = 9, Height = 32 };
        _btnAccLogout.Click += async (_, _) => await AccountActionAsync("logout");

        var lblUser = Theme.MakeLabel("Usuario de la cuenta", 8.6f, Theme.Dim);
        var lblPass = Theme.MakeLabel("Contrasena", 8.6f, Theme.Dim);
        _tbAccUser = new RoundedTextBox();
        _tbAccPass = new RoundedTextBox { Secret = true };
        var lblNick = Theme.MakeLabel("Nickname (solo al crear cuenta)", 8.6f, Theme.Dim);
        _tbAccNick = new RoundedTextBox();
        _accNickHint = Theme.MakeLabel("Si lo dejas vacio se usara el nombre de usuario.", 8.3f, Theme.Dim);
        _accNickHint.AutoSize = false;
        _accNickHint.AutoEllipsis = true;

        _btnAccLogin = new P4Button("Iniciar sesion", ButtonKind.Accent) { Font = Theme.F(9.2f, FontStyle.Bold), Radius = 10, Height = 38 };
        _btnAccLogin.Click += async (_, _) => await AccountActionAsync("login");
        _btnAccRegister = new P4Button("Crear cuenta", ButtonKind.Secondary) { Font = Theme.F(9.2f, FontStyle.Bold), Radius = 10, Height = 38 };
        _btnAccRegister.Click += async (_, _) => await AccountActionAsync("register");
        _accResult = Theme.MakeLabel("", 8.8f, Theme.Dim);
        _accResult.AutoSize = false;

        _accountCard.Controls.AddRange(new Control[]
        {
            title, lead, _accStatusTitle, _accStatusDetail, _btnAccCheck, _btnAccLogout,
            lblUser, lblPass, _tbAccUser, _tbAccPass, lblNick, _tbAccNick, _accNickHint,
            _btnAccLogin, _btnAccRegister, _accResult,
        });
        _accountView.Controls.Add(_accountCard);
        return _accountView;
    }

    private void LayoutAccountView()
    {
        if (_accountView == null) return;
        int avail = _accountView.ClientSize.Width;
        if (avail < 400) avail = Math.Max(700, ClientSize.Width - 230);
        int w = Math.Min(820, Math.Max(520, avail - 56));
        int x = Math.Max(20, (avail - w) / 2);
        _accountCard.SetBounds(x, 22, w, 460);
        _accountView.AutoScrollMinSize = new Size(0, 22 + 460 + 22);
    }

    private void LayoutAccountCard()
    {
        if (_accountCard == null) return;
        int w = _accountCard.ClientSize.Width;
        int inner = Math.Max(220, w - 40);
        foreach (var c in _accountCard.Controls)
        {
            if (c is Label lbl && lbl.Text.StartsWith("Opcional para jugar"))
                lbl.SetBounds(20, 40, inner, 36);
        }
        _accStatusDetail.SetBounds(20, 108, inner, 40);
        _btnAccCheck.SetBounds(20, 158, 146, 32);
        _btnAccLogout.SetBounds(176, 158, 200, 32);

        int col = (inner - 16) / 2;
        int x2 = 20 + col + 16;
        foreach (var c in _accountCard.Controls)
        {
            if (c is Label lbl && lbl.Text == "Usuario de la cuenta")
                lbl.Location = new Point(20, 208);
            else if (c is Label lbl2 && lbl2.Text == "Contrasena")
                lbl2.Location = new Point(x2, 208);
            else if (c is Label lbl3 && lbl3.Text.StartsWith("Nickname"))
                lbl3.Location = new Point(20, 272);
        }
        _tbAccUser.SetBounds(20, 226, col, 36);
        _tbAccPass.SetBounds(x2, 226, col, 36);
        _tbAccNick.SetBounds(20, 290, col, 36);
        _accNickHint.SetBounds(x2, 294, col, 30);
        _btnAccLogin.SetBounds(20, 350, 144, 38);
        _btnAccRegister.SetBounds(176, 350, 130, 38);
        _accResult.SetBounds(20, 402, inner, 36);
    }

    private void SetAccountResult(string text, Color color)
    {
        if (_accResult == null) return;
        _accResult.Text = text ?? "";
        _accResult.ForeColor = color;
    }

    private void RefreshAccountState()
    {
        if (_accStatusTitle == null) return;
        var acct = _cfg.Account ?? new AccountConfig();
        bool has = !string.IsNullOrEmpty(acct.Pid);
        if (has)
        {
            _accStatusTitle.Text = DisplayName(acct);
            _accStatusTitle.ForeColor = Theme.Text;
            _accStatusDetail.Text =
                $"Usuario: {acct.Username}\nPID: {acct.Pid}\nSesion: {(string.IsNullOrEmpty(acct.Token) ? "sin token" : "token guardado")}";
        }
        else
        {
            _accStatusTitle.Text = "Sesion no iniciada";
            _accStatusTitle.ForeColor = Theme.Dim;
            _accStatusDetail.Text =
                "Puedes jugar sin cuenta (PID generico local) o iniciar sesion para tener un PID estable y rankings.";
        }
        _btnAccLogin.Enabled = !_accountBusy;
        _btnAccRegister.Enabled = !_accountBusy;
        _btnAccLogout.Enabled = has && !_accountBusy;
        _btnAccCheck.Enabled = has && !_accountBusy;
    }

    private async Task AccountActionAsync(string op)
    {
        if (_accountBusy) return;
        _accountBusy = true;
        RefreshAccountState();
        try
        {
            if (op == "logout")
            {
                var acct = _cfg.Account ?? new AccountConfig();
                if (string.IsNullOrEmpty(acct.Pid))
                {
                    SetAccountResult("No hay cuenta iniciada.", Theme.Dim);
                    return;
                }
                if (!string.IsNullOrEmpty(acct.Token))
                    await ApiClient.SendAsync("POST", _cfg.Server, "/api/account/logout", new System.Text.Json.Nodes.JsonObject(), acct.Token);
                _cfg.Account = new AccountConfig();
                SaveConfig();
                _tbAccPass.Value = "";
                SetAccountResult("Sesion cerrada y cuenta olvidada en este launcher.", Theme.Green);
                RefreshState();
                return;
            }

            string username = _tbAccUser.Value.Trim();
            string password = _tbAccPass.Value;
            if (username.Length == 0 || password.Length == 0)
            {
                SetAccountResult("Usuario y contrasena son obligatorios.", Theme.Red);
                return;
            }
            SetAccountResult(op == "register" ? "Creando cuenta..." : "Iniciando sesion...", Theme.Dim);
            var payload = new System.Text.Json.Nodes.JsonObject
            {
                ["username"] = username,
                ["password"] = password,
            };
            string nickname = _tbAccNick.Value.Trim();
            if (op == "register")
                payload["nickname"] = nickname.Length > 0 ? nickname : username;

            var res = await ApiClient.SendAsync("POST", _cfg.Server,
                op == "register" ? "/api/account/register" : "/api/account/login", payload);
            if (res.Ok && res.Obj != null)
            {
                _cfg.Account = new AccountConfig
                {
                    Pid = ApiClient.JsonStr(res.Obj, "pid"),
                    Token = ApiClient.JsonStr(res.Obj, "token"),
                    Nickname = ApiClient.JsonStr(res.Obj, "nickname"),
                    Username = ApiClient.JsonStr(res.Obj, "username"),
                };
                if (string.IsNullOrEmpty(_cfg.Account.Nickname))
                    _cfg.Account.Nickname = nickname.Length > 0 ? nickname : username;
                if (string.IsNullOrEmpty(_cfg.Account.Username))
                    _cfg.Account.Username = username;
                SaveConfig();
                _tbAccPass.Value = "";
                SetAccountResult(op == "register" ? "Cuenta creada e iniciada." : "Sesion iniciada.", Theme.Green);
                RefreshState();
            }
            else
            {
                SetAccountResult(string.IsNullOrEmpty(res.Error) ? $"HTTP {res.Status}" : res.Error, Theme.Red);
            }
        }
        finally
        {
            _accountBusy = false;
            RefreshAccountState();
        }
    }

    private async Task AccountCheckAsync()
    {
        if (_accountBusy) return;
        _accountBusy = true;
        RefreshAccountState();
        try
        {
            var acct = _cfg.Account ?? new AccountConfig();
            if (string.IsNullOrEmpty(acct.Pid))
            {
                SetAccountResult("No hay ninguna cuenta iniciada.", Theme.Dim);
                return;
            }
            if (string.IsNullOrEmpty(acct.Token))
            {
                SetAccountResult("La cuenta no tiene token de sesion; vuelve a iniciar sesion.", Theme.Red);
                return;
            }
            SetAccountResult("Comprobando sesion...", Theme.Dim);
            var res = await ApiClient.SendAsync("GET", _cfg.Server, "/api/account/me", token: acct.Token);
            if (res.Ok && res.Obj != null)
            {
                string username = ApiClient.JsonStr(res.Obj, "username");
                string nickname = ApiClient.JsonStr(res.Obj, "nickname");
                string pid = ApiClient.JsonStr(res.Obj, "pid");
                if (username.Length > 0) acct.Username = username;
                if (nickname.Length > 0) acct.Nickname = nickname;
                if (pid.Length > 0) acct.Pid = pid;
                SaveConfig();
                RefreshState();
                SetAccountResult("Sesion valida en el servidor.", Theme.Green);
            }
            else if (res.Status == 401)
            {
                SetAccountResult("Token caducado (vuelve a iniciar sesion).", Theme.Red);
            }
            else
            {
                SetAccountResult($"No se pudo comprobar la sesion: {(string.IsNullOrEmpty(res.Error) ? "HTTP " + res.Status : res.Error)}", Theme.Red);
            }
        }
        finally
        {
            _accountBusy = false;
            RefreshAccountState();
        }
    }
}
