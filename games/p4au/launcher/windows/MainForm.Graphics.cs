using System.Diagnostics;

namespace P4AuLauncher;

public partial class MainForm
{
    private Panel _graphicsView;
    private CardPanel _graphicsCard, _ostCard;
    private ComboBox _cbSceneScale, _cbGraphicsQuality;
    private CheckBox _chkShowFps, _chkFullscreen, _chkOptMode, _chkOstEnabled;
    private Label _graphicsResult, _ostFolderLabel;
    private bool _ostFieldLoading, _optFieldLoading;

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
        _chkOptMode = MakeGraphicsCheck("Modo de optimizacion: 50%, LOD bajo, sin bloom/sombras y frameskip automatico");
        _chkOptMode.CheckedChanged += (_, _) => {
            if (_optFieldLoading) return;
            if (_chkOptMode.Checked)
            {
                _optFieldLoading = true;
                _cbSceneScale.SelectedIndex = 2;
                _cbGraphicsQuality.SelectedIndex = 2;
                _chkShowFps.Checked = false;
                _optFieldLoading = false;
            }
            UpdateOptimizationControls();
        };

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
            _chkShowFps, _chkFullscreen, _chkOptMode, btnGraphicsSave, btnGraphicsReset, _graphicsResult, note,
        });
        _graphicsView.Controls.Add(_graphicsCard);

        // ---- Música personalizada (OST) ----
        _ostCard = new CardPanel { Radius = 16 };
        _ostCard.Resize += (_, _) => LayoutOstCard();
        var ostTitle = Theme.MakeLabel("Musica personalizada (OST)", 11.5f, Theme.Text, FontStyle.Bold);
        var ostLead = Theme.MakeLabel(
            "Anade tus MP3/WAV/HCA como pistas seleccionables en Opciones > Sonido e idioma > Musica del menu " +
            "principal y en el selector de musica de combate, sin modificar los BGM originales. Los .hca conservan " +
            "su loop interno. En online la pista se comparte con el rival por P2P.",
            8.8f, Theme.Dim);
        ostLead.AutoSize = false;
        _chkOstEnabled = MakeGraphicsCheck("Activar OST personalizado (carpeta custom_ost)");
        _chkOstEnabled.CheckedChanged += (_, _) => {
            if (_ostFieldLoading) return;
            _cfg.OstEnabled = _chkOstEnabled.Checked;
            SaveConfig();
        };
        _ostFolderLabel = Theme.MakeLabel("", 8.3f, Theme.Dim);
        _ostFolderLabel.AutoSize = false;
        _ostFolderLabel.AutoEllipsis = true;
        var btnOpenOst = new P4Button("Abrir carpeta OST", ButtonKind.Secondary)
        {
            Font = Theme.F(8.8f, FontStyle.Bold),
            Radius = 9,
            Height = 36,
        };
        btnOpenOst.Click += (_, _) => {
            try
            {
                string dir = Path.Combine(_paths.DataRoot, "custom_ost");
                Directory.CreateDirectory(dir);
                Process.Start(new ProcessStartInfo("explorer.exe", '"' + dir + '"') { UseShellExecute = true });
            }
            catch (Exception ex)
            {
                Dialogs.Info(this, "OST personalizado", "No se pudo abrir la carpeta: " + ex.Message, true);
            }
        };
        var ostNote = Theme.MakeLabel(
            "Anade .mp3, .wav o .hca a private\\p4au\\custom_ost (hasta 86 pistas; playlist.txt fija el orden). " +
            "Apareceran como opciones extra en los selectores de musica del juego. El volumen se ajusta en Opciones -> Sonido e idioma -> Volumen del OST (se guarda en custom_ost\\volume.txt).",
            8.1f, Theme.Dim);
        ostNote.AutoSize = false;
        ostNote.AutoEllipsis = true;
        _ostCard.Controls.AddRange(new Control[]
        {
            ostTitle, ostLead, _chkOstEnabled, _ostFolderLabel, btnOpenOst, ostNote,
        });
        _graphicsView.Controls.Add(_ostCard);
        return _graphicsView;
    }

    private void LayoutOstCard()
    {
        if (_ostCard == null) return;
        int w = _ostCard.ClientSize.Width;
        int inner = Math.Max(220, w - 40);
        if (_ostCard.Controls.Count < 6) return;
        Control[] c = _ostCard.Controls.Cast<Control>().ToArray();
        c[0].Location = new Point(20, 14);
        c[1].SetBounds(20, 38, inner, 38);
        c[2].SetBounds(20, 86, inner, 28);
        c[3].SetBounds(20, 120, inner, 22);
        c[4].SetBounds(20, 150, 180, 36);
        c[5].SetBounds(20, 194, inner, 34);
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
        _graphicsCard.SetBounds(x, 18, w, 574);
        _ostCard.SetBounds(x, 608, w, 240);
        _graphicsView.AutoScrollMinSize = new Size(0, 608 + 240 + 18);
    }

    private void LayoutGraphicsCard()
    {
        if (_graphicsCard == null) return;
        int w = _graphicsCard.ClientSize.Width;
        int inner = Math.Max(220, w - 40);
        var controls = _graphicsCard.Controls;
        if (controls.Count < 15) return;
        Control[] c = controls.Cast<Control>().ToArray();
        // Built in BuildGraphicsView order: title, lead, lblScene, lblSceneNote, cbScene, lblQuality,
        // lblQualityNote, cbQuality, chkFps, chkFullscreen, chkOpt, save, reset, result, note.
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
        c[10].SetBounds(20, 370, inner, 28);
        c[11].SetBounds(20, 412, 190, 36);
        c[12].SetBounds(220, 412, 220, 36);
        c[13].SetBounds(20, 462, inner, 24);
        c[14].SetBounds(20, 494, inner, 36);
    }

    private void UpdateOptimizationControls()
    {
        if (_chkOptMode == null || _cbSceneScale == null || _cbGraphicsQuality == null || _chkShowFps == null) return;
        bool on = _chkOptMode.Checked;
        _cbSceneScale.Enabled = !on;
        _cbGraphicsQuality.Enabled = !on;
        _chkShowFps.Enabled = !on;
    }

    private void ApplyGraphicsToFields()
    {
        if (_cbSceneScale == null || _cbGraphicsQuality == null || _chkShowFps == null || _chkFullscreen == null) return;
        _optFieldLoading = true;
        if (_chkOptMode != null) _chkOptMode.Checked = _cfg.OptMode;
        _cbSceneScale.SelectedIndex = _cfg.OptMode ? 2 : _cfg.SceneScale == "0.75" ? 1 : _cfg.SceneScale == "0.5" ? 2 : 0;
        _cbGraphicsQuality.SelectedIndex = _cfg.OptMode ? 2 : _cfg.Graphics == "medium" ? 1 : _cfg.Graphics == "low" ? 2 : 0;
        _chkShowFps.Checked = !_cfg.OptMode && _cfg.ShowFps;
        _chkFullscreen.Checked = _cfg.Fullscreen;
        _optFieldLoading = false;
        UpdateOptimizationControls();
        if (_chkOstEnabled != null)
        {
            _ostFieldLoading = true;
            _chkOstEnabled.Checked = _cfg.OstEnabled;
            _ostFieldLoading = false;
        }
        if (_ostFolderLabel != null) _ostFolderLabel.Text = Path.Combine(_paths.DataRoot, "custom_ost");
    }

    private void SaveGraphicsSettings(bool reset)
    {
        if (_cbSceneScale == null || _cbGraphicsQuality == null || _chkShowFps == null || _chkFullscreen == null) return;
        if (reset)
        {
            _optFieldLoading = true;
            if (_chkOptMode != null) _chkOptMode.Checked = false;
            _optFieldLoading = false;
            _cbSceneScale.SelectedIndex = 0;
            _cbGraphicsQuality.SelectedIndex = 0;
            _chkShowFps.Checked = true;
            _chkFullscreen.Checked = false;
            UpdateOptimizationControls();
        }
        bool opt = _chkOptMode != null && _chkOptMode.Checked;
        _cfg.OptMode = opt;
        _cfg.SceneScale = opt ? "0.5" : _cbSceneScale.SelectedIndex == 1 ? "0.75" : _cbSceneScale.SelectedIndex == 2 ? "0.5" : "1.0";
        _cfg.Graphics = opt ? "low" : _cbGraphicsQuality.SelectedIndex == 1 ? "medium" : _cbGraphicsQuality.SelectedIndex == 2 ? "low" : "high";
        _cfg.ShowFps = !opt && _chkShowFps.Checked;
        _cfg.Fullscreen = _chkFullscreen.Checked;
        if (SaveConfig())
        {
            _graphicsResult.Text = reset
                ? "Valores originales restaurados. Se aplican al siguiente inicio del juego."
                : opt
                    ? "Modo de optimizacion guardado. Se aplica al siguiente inicio del juego."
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
