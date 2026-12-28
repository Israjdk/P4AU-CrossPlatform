namespace P4AuLauncher;

public partial class MainForm
{
    private Panel _graphicsView;
    private CardPanel _graphicsCard;
    private ComboBox _cbSceneScale, _cbGraphicsQuality;
    private CheckBox _chkShowFps, _chkFullscreen;
    private Label _graphicsResult;

    private Panel BuildGraphicsView()
    {
        _graphicsView = new Panel { BackColor = Theme.Bg, AutoScroll = true };
        _graphicsView.Resize += (_, _) => LayoutGraphicsView();

        _graphicsCard = new CardPanel { Radius = 16 };
        _graphicsCard.Resize += (_, _) => LayoutGraphicsCard();

        var title = Theme.MakeLabel("Configuracion grafica", 11.5f, Theme.Text, FontStyle.Bold);
        title.Location = new Point(20, 16);
        var lead = Theme.MakeLabel(
            "Ajusta el coste grafico para PCs menos potentes, como el modo rendimiento de Android. " +
            "Se aplica al siguiente inicio del juego; la interfaz no se reescala.",
            8.8f, Theme.Dim);
        lead.AutoSize = false;

        var lblScene = Theme.MakeLabel("Escala de render 3D (escena)", 8.8f, Theme.Text, FontStyle.Bold);
        var lblSceneNote = Theme.MakeLabel(
            "100% es la calidad original (1280x768). 75% y 50% reducen solo la resolucion interna del 3D; la interfaz sigue nitida.",
            8.3f, Theme.Dim);
        lblSceneNote.AutoSize = false;
        lblSceneNote.AutoEllipsis = true;
        _cbSceneScale = MakeGraphicsCombo();
        _cbSceneScale.Items.AddRange(new object[]
        {
            "100% - calidad completa (original)",
            "75% - equilibrado",
            "50% - rendimiento (recomendado en GPUs integradas)",
        });

        var lblQuality = Theme.MakeLabel("Calidad grafica 3D (LOD de texturas)", 8.8f, Theme.Text, FontStyle.Bold);
        var lblQualityNote = Theme.MakeLabel(
            "Alta es el original. Media/Baja usan mipmaps mas pequenos en los dibujos 3D (menos ancho de banda de textura), como en el launcher de Android.",
            8.3f, Theme.Dim);
        lblQualityNote.AutoSize = false;
        lblQualityNote.AutoEllipsis = true;
        _cbGraphicsQuality = MakeGraphicsCombo();
        _cbGraphicsQuality.Items.AddRange(new object[]
        {
            "Alta - sin sesgo (original)",
            "Media - LOD +0.5",
            "Baja - LOD +1.0 (mas rendimiento)",
        });

        _chkShowFps = MakeGraphicsCheck("Mostrar contador de FPS en pantalla");
        _chkFullscreen = MakeGraphicsCheck("Iniciar en pantalla completa (F11 lo alterna en juego)");

        var btnGraphicsSave = new P4Button("Guardar configuracion", ButtonKind.Accent)
        {
            Font = Theme.F(8.8f, FontStyle.Bold),
            Radius = 9,
            Height = 36,
        };
        btnGraphicsSave.Click += (_, _) => SaveGraphicsSettings(false);
        var btnGraphicsReset = new P4Button("Restaurar valores originales", ButtonKind.Secondary)
        {
            Font = Theme.F(8.8f, FontStyle.Bold),
            Radius = 9,
            Height = 36,
        };
        btnGraphicsReset.Click += (_, _) => SaveGraphicsSettings(true);

        _graphicsResult = Theme.MakeLabel("", 8.6f, Theme.Dim);
        _graphicsResult.AutoSize = false;
        _graphicsResult.AutoEllipsis = true;

        var note = Theme.MakeLabel(
            "Tambien se pueden probar variables NX_* avanzadas en private\\p4au\\config.txt (se leen al iniciar; lo guardado aqui tiene prioridad).",
            8.1f, Theme.Dim);
        note.AutoSize = false;
        note.AutoEllipsis = true;

        _graphicsCard.Controls.AddRange(new Control[]
        {
            title, lead, lblScene, lblSceneNote, _cbSceneScale, lblQuality, lblQualityNote, _cbGraphicsQuality,
            _chkShowFps, _chkFullscreen, btnGraphicsSave, btnGraphicsReset, _graphicsResult, note,
        });
        _graphicsView.Controls.Add(_graphicsCard);
        return _graphicsView;
    }

    private static ComboBox MakeGraphicsCombo()
    {
        return new ComboBox
        {
            DropDownStyle = ComboBoxStyle.DropDownList,
            FlatStyle = FlatStyle.Flat,
            BackColor = Theme.FieldBg,
            ForeColor = Theme.Text,
            Font = Theme.F(9.5f),
            IntegralHeight = false,
        };
    }

    private static CheckBox MakeGraphicsCheck(string text)
    {
        return new CheckBox
        {
            Text = text,
            AutoSize = false,
            BackColor = Theme.Panel,
            ForeColor = Theme.Text,
            Font = Theme.F(8.8f),
            FlatStyle = FlatStyle.Flat,
            CheckAlign = ContentAlignment.MiddleLeft,
            TextAlign = ContentAlignment.MiddleLeft,
            UseMnemonic = false,
            Cursor = Cursors.Hand,
        };
    }

    private void LayoutGraphicsView()
    {
        if (_graphicsView == null) return;
        int avail = _graphicsView.ClientSize.Width;
        if (avail < 400) avail = Math.Max(700, ClientSize.Width - 230);
        int w = Math.Min(960, Math.Max(520, avail - 56));
        int x = Math.Max(20, (avail - w) / 2);
        _graphicsCard.SetBounds(x, 18, w, 540);
        _graphicsView.AutoScrollMinSize = new Size(0, 18 + 540 + 18);
    }

    private void LayoutGraphicsCard()
    {
        if (_graphicsCard == null) return;
        int w = _graphicsCard.ClientSize.Width;
        int inner = Math.Max(220, w - 40);
        var controls = _graphicsCard.Controls;
        if (controls.Count < 14) return;
        Control[] c = controls.Cast<Control>().ToArray();
        // Built in BuildGraphicsView order: title, lead, lblScene, lblSceneNote, cbScene, lblQuality,
        // lblQualityNote, cbQuality, chkFps, chkFullscreen, save, reset, result, note.
        c[0].Location = new Point(20, 14);
        c[1].SetBounds(20, 38, inner, 36);
        c[2].Location = new Point(20, 86);
        c[3].SetBounds(20, 108, inner, 32);
        c[4].SetBounds(20, 142, Math.Min(inner, 560), 34);
        c[5].Location = new Point(20, 194);
        c[6].SetBounds(20, 216, inner, 32);
        c[7].SetBounds(20, 250, Math.Min(inner, 560), 34);
        c[8].SetBounds(20, 306, inner, 28);
        c[9].SetBounds(20, 338, inner, 28);
        c[10].SetBounds(20, 388, 190, 36);
        c[11].SetBounds(220, 388, 220, 36);
        c[12].SetBounds(20, 438, inner, 24);
        c[13].SetBounds(20, 470, inner, 36);
    }

    private void ApplyGraphicsToFields()
    {
        if (_cbSceneScale == null || _cbGraphicsQuality == null || _chkShowFps == null || _chkFullscreen == null) return;
        _cbSceneScale.SelectedIndex = _cfg.SceneScale == "0.75" ? 1 : _cfg.SceneScale == "0.5" ? 2 : 0;
        _cbGraphicsQuality.SelectedIndex = _cfg.Graphics == "medium" ? 1 : _cfg.Graphics == "low" ? 2 : 0;
        _chkShowFps.Checked = _cfg.ShowFps;
        _chkFullscreen.Checked = _cfg.Fullscreen;
    }

    private void SaveGraphicsSettings(bool reset)
    {
        if (_cbSceneScale == null || _cbGraphicsQuality == null || _chkShowFps == null || _chkFullscreen == null) return;
        if (reset)
        {
            _cbSceneScale.SelectedIndex = 0;
            _cbGraphicsQuality.SelectedIndex = 0;
            _chkShowFps.Checked = true;
            _chkFullscreen.Checked = false;
        }
        _cfg.SceneScale = _cbSceneScale.SelectedIndex == 1 ? "0.75" : _cbSceneScale.SelectedIndex == 2 ? "0.5" : "1.0";
        _cfg.Graphics = _cbGraphicsQuality.SelectedIndex == 1 ? "medium" : _cbGraphicsQuality.SelectedIndex == 2 ? "low" : "high";
        _cfg.ShowFps = _chkShowFps.Checked;
        _cfg.Fullscreen = _chkFullscreen.Checked;
        if (SaveConfig())
        {
            _graphicsResult.Text = reset
                ? "Valores originales restaurados. Se aplican al siguiente inicio del juego."
                : "Configuracion grafica guardada. Se aplica al siguiente inicio del juego.";
            _graphicsResult.ForeColor = Theme.Green;
        }
        else
        {
            _graphicsResult.Text = "No se pudo guardar la configuracion grafica.";
            _graphicsResult.ForeColor = Theme.Red;
        }
    }
}
