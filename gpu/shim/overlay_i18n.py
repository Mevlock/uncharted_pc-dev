# The in-game menu's translations (the overlay, Insert or L3+R3): the one place they are edited.
# After a change run `python tools/make_overlay_i18n.py` (writes bbport_overlay_i18n.inc, which the build uses) and
# `python tools/make_overlay_i18n.py --check` (every text marked T(), TI(), N_() or tr() in bbport_overlay.cpp and
# bbport_saves.cpp has all seven languages with the same %s / {} placeholders). New Japanese characters also need the
# font subset rebuilt: tools/make_overlay_font_ja.py.
# Russian is the seventh language: the RUSSIAN dict at the end (English -> Russian) holds the texts the launcher does
# not translate identically; the tool takes every other Russian text from the launcher's own table.
#
# Wording follows the launcher's (launcher/uncharted_i18n*.py): tú / você / vous / du / tu, Japanese polite UI style.
# Checkpoint names and chapter titles are the games' own and stay English.


def L(es, pt, fr, de, it, ja):
    return {'es': es, 'pt': pt, 'fr': fr, 'de': de, 'it': it, 'ja': ja}


TRANSLATIONS = {
    # ---- Controls page (keyboard and mouse; texts shared with the launcher's Controls page) ---------------------
    'Cross ✕': L(
        'Cruz ✕', 'Cruz ✕', 'Croix ✕', 'Kreuz ✕', 'Croce ✕', 'バツ ×'),
    'Circle ○': L(
        'Círculo ○', 'Círculo ○', 'Rond ○', 'Kreis ○', 'Cerchio ○', 'マル ○'),
    'Square □': L(
        'Cuadrado □', 'Quadrado □', 'Carré □', 'Quadrat □', 'Quadrato □', 'シカク'),
    'Triangle △': L(
        'Triángulo △', 'Triângulo △', 'Triangle △', 'Dreieck △', 'Triangolo △', 'サンカク △'),
    'L2 (aim)': L(
        'L2 (apuntar)', 'L2 (mirar)', 'L2 (viser)', 'L2 (zielen)', 'L2 (mira)', 'L2（照準）'),
    'R2 (fire)': L(
        'R2 (disparar)', 'R2 (atirar)', 'R2 (tirer)', 'R2 (schießen)', 'R2 (spara)', 'R2（ショット）'),
    'Options': L(
        'Options', 'Options', 'Options', 'Options', 'Options', 'OPTIONS'),
    'Touchpad': L(
        'Panel táctil', 'Touchpad', 'Pavé tactile', 'Touchpad', 'Touchpad', 'タッチパッド'),
    'D-pad up': L(
        'Cruceta arriba', 'Direcional para cima', 'Croix directionnelle haut', 'Steuerkreuz oben', 'Croce direzionale su', '方向キー上'),
    'D-pad down': L(
        'Cruceta abajo', 'Direcional para baixo', 'Croix directionnelle bas', 'Steuerkreuz unten', 'Croce direzionale giù', '方向キー下'),
    'D-pad left': L(
        'Cruceta izquierda', 'Direcional para a esquerda', 'Croix directionnelle gauche', 'Steuerkreuz links', 'Croce direzionale sinistra', '方向キー左'),
    'D-pad right': L(
        'Cruceta derecha', 'Direcional para a direita', 'Croix directionnelle droite', 'Steuerkreuz rechts', 'Croce direzionale destra', '方向キー右'),
    'Move forward': L(
        'Avanzar', 'Mover para frente', 'Avancer', 'Vorwärts gehen', 'Muoviti avanti', '前に移動'),
    'Move back': L(
        'Retroceder', 'Mover para trás', 'Reculer', 'Rückwärts gehen', 'Muoviti indietro', '後ろに移動'),
    'Move left': L(
        'Moverse a la izquierda', 'Mover para a esquerda', 'Aller à gauche', 'Nach links gehen', 'Muoviti a sinistra', '左に移動'),
    'Move right': L(
        'Moverse a la derecha', 'Mover para a direita', 'Aller à droite', 'Nach rechts gehen', 'Muoviti a destra', '右に移動'),
    'Look up': L(
        'Mirar arriba', 'Olhar para cima', 'Regarder en haut', 'Nach oben schauen', 'Guarda in alto', '上を見る'),
    'Look down': L(
        'Mirar abajo', 'Olhar para baixo', 'Regarder en bas', 'Nach unten schauen', 'Guarda in basso', '下を見る'),
    'Look left': L(
        'Mirar a la izquierda', 'Olhar para a esquerda', 'Regarder à gauche', 'Nach links schauen', 'Guarda a sinistra', '左を見る'),
    'Look right': L(
        'Mirar a la derecha', 'Olhar para a direita', 'Regarder à droite', 'Nach rechts schauen', 'Guarda a destra', '右を見る'),
    'Turn valve / wheel counter-clockwise (hold)': L(
        'Girar válvula / rueda en sentido antihorario (mantener)', 'Girar válvula / roda no sentido anti-horário (segurar)', 'Tourner une vanne / roue dans le sens antihoraire (maintenir)', 'Ventil / Rad gegen den Uhrzeigersinn drehen (halten)', 'Girare valvola / ruota in senso antiorario (tenere premuto)', 'バルブ／ハンドルを左回りに回す（押したまま）'),
    'Turn valve / wheel clockwise (hold)': L(
        'Girar válvula / rueda en sentido horario (mantener)', 'Girar válvula / roda no sentido horário (segurar)', 'Tourner une vanne / roue dans le sens horaire (maintenir)', 'Ventil / Rad im Uhrzeigersinn drehen (halten)', 'Girare valvola / ruota in senso orario (tenere premuto)', 'バルブ／ハンドルを右回りに回す（押したまま）'),
    'Walk (hold with the movement keys)': L(
        'Caminar (mantener con las teclas de movimiento)', 'Andar (segurar com as teclas de movimento)', 'Marcher (maintenir avec les touches de déplacement)', 'Gehen (mit den Bewegungstasten halten)', 'Camminare (tenere premuto con i tasti di movimento)', 'あるく（移動キーと同時に押したまま）'),
    'The game was not started from the launcher (no input.ini): changes are not saved.': L(
        'El juego no se inició desde el launcher (no hay input.ini): los cambios no se guardan.', 'O jogo não foi iniciado pelo launcher (sem input.ini): as mudanças não são salvas.', 'Le jeu n’a pas été lancé depuis le launcher (pas d’input.ini) : les changements ne sont pas enregistrés.', 'Das Spiel wurde nicht über den Launcher gestartet (keine input.ini): Änderungen werden nicht gespeichert.', 'Il gioco non è stato avviato dal launcher (nessun input.ini): le modifiche non vengono salvate.', 'ゲームがランチャーから起動されていません（input.ini がありません）。変更は保存されません。'),
    'Could not write input.ini.': L(
        'No se pudo escribir input.ini.', 'Não foi possível gravar o input.ini.', 'Impossible d’écrire input.ini.', 'input.ini konnte nicht geschrieben werden.', 'Impossibile scrivere input.ini.', 'input.ini を書き込めませんでした。'),
    'binding removed': L(
        'asignación quitada', 'atribuição removida', 'touche retirée', 'Belegung entfernt', 'assegnazione rimossa', 'キーの設定を削除しました'),
    'Cancelled.': L(
        'Cancelado.', 'Cancelado.', 'Annulé.', 'Abgebrochen.', 'Annullato.', 'キャンセルしました。'),
    'Insert opens the in-game settings menu.': L(
        'Insert abre el menú de ajustes del juego.', 'Insert abre o menu de configurações dentro do jogo.', 'Insert ouvre le menu des paramètres en jeu.', 'Insert öffnet das Einstellungsmenü im Spiel.', 'Insert apre il menu delle impostazioni nel gioco.', 'Insert でゲーム内の設定メニューが開きます。'),
    'Left Alt frees the mouse cursor while held.': L(
        'Alt izquierdo libera el cursor del ratón mientras lo mantienes pulsado.', 'Alt esquerdo libera o cursor do mouse enquanto você o segura.', 'Alt gauche libère le curseur de la souris tant que vous le maintenez.', 'Linkes Alt gibt den Mauszeiger frei, solange du es hältst.', 'Alt sinistro libera il cursore del mouse finché lo tieni premuto.', '左 Alt を押している間はマウスカーソルを使えます。'),
    "Keyboard and mouse: the same settings as the launcher's Controls page, saved in input.ini. Changes work at once; the launcher takes them over the next time it starts.": L(
        'Teclado y ratón: los mismos ajustes que la página Controles del launcher, guardados en input.ini. Los cambios funcionan al instante; el launcher los adopta la próxima vez que se inicie.', 'Teclado e mouse: as mesmas configurações da página Controles do launcher, salvas no input.ini. As mudanças valem na hora; o launcher as adota na próxima vez que iniciar.', 'Clavier et souris : les mêmes réglages que la page Commandes du launcher, enregistrés dans input.ini. Les changements s’appliquent tout de suite ; le launcher les reprend à son prochain démarrage.', 'Tastatur und Maus: dieselben Einstellungen wie auf der Seite Steuerung des Launchers, gespeichert in input.ini. Änderungen wirken sofort; der Launcher übernimmt sie beim nächsten Start.', 'Tastiera e mouse: le stesse impostazioni della pagina Comandi del launcher, salvate in input.ini. Le modifiche valgono subito; il launcher le adotta al prossimo avvio.', 'キーボードとマウス: ランチャーの Controls ページと同じ設定で、input.ini に保存されます。変更はすぐに反映され、ランチャーは次回の起動時にそれを使います。'),
    'Look around with the mouse': L(
        'Mover la cámara con el ratón', 'Mover a câmera com o mouse', 'Orienter la caméra avec la souris', 'Mit der Maus umsehen', 'Guarda intorno con il mouse', 'マウスでカメラを動かす'),
    'The cursor stays in the game window; hold Left Alt (or switch windows) to free it.': L(
        'El cursor se queda en la ventana del juego; mantén Alt izquierdo (o cambia de ventana) para liberarlo.', 'O cursor fica na janela do jogo; segure Alt esquerdo (ou troque de janela) para liberá-lo.', 'Le curseur reste dans la fenêtre du jeu ; maintenez Alt gauche (ou changez de fenêtre) pour le libérer.', 'Der Mauszeiger bleibt im Spielfenster; halte linkes Alt (oder wechsle das Fenster), um ihn freizugeben.', 'Il cursore resta nella finestra del gioco; tieni premuto Alt sinistro (o cambia finestra) per liberarlo.', 'カーソルはゲームのウィンドウ内にとどまります。左 Alt を押している間（またはウィンドウを変えると）使えます。'),
    'Invert the mouse vertically': L(
        'Invertir verticalmente el ratón', 'Inverter o mouse verticalmente', 'Inverser verticalement la souris', 'Maus vertikal umkehren', 'Inverti verticalmente il mouse', 'マウスの上下を反転'),
    'Keyboard and mouse buttons': L(
        'Teclado y botones del ratón', 'Teclado e botões do mouse', 'Clavier et boutons de la souris', 'Tastatur- und Maustasten', 'Tasti di tastiera e mouse', 'キーボードとマウスのボタン'),
    'Click a box, then press a key or a mouse button (the wheel counts too); Esc cancels. x removes a binding. Each action can have two.': L(
        'Haz clic en una casilla y pulsa una tecla o un botón del ratón (la rueda también cuenta); Esc cancela. x quita una asignación. Cada acción puede tener dos.', 'Clique em uma caixa e pressione uma tecla ou um botão do mouse (a roda também conta); Esc cancela. x remove uma atribuição. Cada ação pode ter duas.', 'Cliquez sur une case, puis appuyez sur une touche ou un bouton de la souris (la molette compte aussi) ; Échap annule. x retire une touche. Chaque action peut en avoir deux.', 'Klicke auf ein Feld und drücke dann eine Taste oder Maustaste (das Mausrad zählt auch); Esc bricht ab. x entfernt eine Belegung. Jede Aktion kann zwei haben.', "Fai clic su una casella, poi premi un tasto o un pulsante del mouse (vale anche la rotellina); Esc annulla. x rimuove un'assegnazione. Ogni azione può averne due.", 'ボックスをクリックしてから、キーまたはマウスのボタンを押してください（ホイールも使えます）。Esc でキャンセルします。x でキーの設定を削除します。それぞれ2つまで設定できます。'),
    'Press a key…': L(
        'Pulsa una tecla…', 'Pressione uma tecla…', 'Appuyez sur une touche…', 'Drücke eine Taste…', 'Premi un tasto…', 'キーを押してください…'),
    'Default keys': L(
        'Teclas predeterminadas', 'Teclas padrão', 'Touches par défaut', 'Standardtasten', 'Tasti predefiniti', 'キーを元に戻す'),
    'Walk speed': L(
        'Velocidad al caminar', 'Velocidade ao andar', 'Vitesse de marche', 'Gehgeschwindigkeit', 'Velocità di camminata', 'あるくスピード'),
    'How far the walk key pushes the stick. Default is 65%; below about 55% the games do not move the character.': L(
        'Cuánto empuja el stick la tecla de caminar. El valor predeterminado es 65%; por debajo de un 55% los juegos no mueven al personaje.', 'Quanto a tecla de andar empurra o analógico. O padrão é 65%; abaixo de uns 55% os jogos não movem o personagem.', 'Jusqu’où la touche de marche pousse le stick. Par défaut 65 % ; en dessous d’environ 55 %, les jeux ne déplacent pas le personnage.', 'Wie weit die Gehtaste den Stick drückt. Standard ist 65 %; unter etwa 55 % bewegen die Spiele die Figur nicht.', 'Quanto il tasto per camminare spinge la levetta. Il predefinito è 65%; sotto circa il 55% i giochi non muovono il personaggio.', 'あるくキーでスティックをどこまで動かすか。初めは65%です。約55%未満ではキャラクターが動きません。'),
    "The controller's buttons, vibration and the button pictures: in the launcher's Controls page.": L(
        'Los botones del mando, la vibración y las imágenes de los botones: en la página Controles del launcher.', 'Os botões do controle, a vibração e as imagens dos botões: na página Controles do launcher.', 'Les boutons de la manette, les vibrations et les images des boutons : dans la page Commandes du launcher.', 'Die Tasten des Controllers, die Vibration und die Tastenbilder: auf der Seite Steuerung des Launchers.', 'I pulsanti del controller, la vibrazione e le immagini dei pulsanti: nella pagina Comandi del launcher.', 'コントローラーのボタン、バイブレーション、ボタンの画像: ランチャーの Controls ページで設定します。'),
    'Controls': L(
        'Controles', 'Controles', 'Commandes', 'Steuerung', 'Comandi', 'コントロール'),
    # ---- Settings page -------------------------------------------------------------------------------------------
    'Uncharted — settings  (Insert / L3+R3)': L(
        'Uncharted — ajustes  (Insert / L3+R3)', 'Uncharted — configurações  (Insert / L3+R3)',
        'Uncharted — réglages  (Insert / L3+R3)', 'Uncharted — Einstellungen  (Insert / L3+R3)',
        'Uncharted — impostazioni  (Insert / L3+R3)', 'Uncharted — 設定  (Insert / L3+R3)'),
    '%.0f FPS  (%.1f ms)   1%% low %.0f': L(
        '%.0f FPS  (%.1f ms)   1%% mín. %.0f', '%.0f FPS  (%.1f ms)   1%% mín. %.0f',
        '%.0f FPS  (%.1f ms)   1%% min. %.0f', '%.0f FPS  (%.1f ms)   1%% Tief %.0f',
        '%.0f FPS  (%.1f ms)   1%% min. %.0f', '%.0f FPS  (%.1f ms)   下位1%% %.0f'),
    "Changes here apply at once, for this session. The launcher's settings apply each time the game starts: set the "
    "same there to keep a change.": L(
        'Los cambios aquí se aplican al instante, solo en esta sesión. Los ajustes del launcher se aplican cada vez que '
        'se inicia el juego: configura lo mismo allí para conservar un cambio.',
        'As mudanças aqui valem na hora, só nesta sessão. As configurações do launcher valem toda vez que o jogo '
        'inicia: defina o mesmo lá para manter uma mudança.',
        'Les changements ici s’appliquent tout de suite, pour cette session. Les réglages du launcher s’appliquent à '
        'chaque démarrage du jeu : faites le même réglage là-bas pour garder un changement.',
        'Änderungen hier gelten sofort, für diese Sitzung. Die Einstellungen des Launchers gelten bei jedem '
        'Spielstart: Stell dort dasselbe ein, um eine Änderung zu behalten.',
        "Le modifiche qui valgono subito, per questa sessione. Le impostazioni del launcher valgono a ogni avvio del "
        "gioco: imposta lo stesso lì per mantenere una modifica.",
        'ここでの変更はすぐに反映され、このセッションのみ有効です。ランチャーの設定はゲーム起動時に毎回適用されます。'
        '変更を残すには、ランチャーでも同じ設定にしてください。'),
    'Settings': L('Ajustes', 'Configurações', 'Réglages', 'Einstellungen', 'Impostazioni', '設定'),
    'Picture': L('Imagen', 'Imagem', 'Image', 'Bild', 'Immagine', '画質'),
    'Rendering %s': L('Renderizado: %s', 'Renderização: %s', 'Rendu : %s', 'Rendern: %s', 'Rendering: %s',
                      'レンダリング: %s'),
    "(the game's own)": L('(la del juego)', '(a do jogo)', '(celle du jeu)', '(die des Spiels)',
                          '(quella del gioco)', '(ゲーム本来)'),
    '(native)': L('(nativa)', '(nativa)', '(native)', '(nativ)', '(nativa)', '(ネイティブ)'),
    '(Quality)': L('(Calidad)', '(Qualidade)', '(Qualité)', '(Qualität)', '(Qualità)', '(クオリティ)'),
    '(Balanced)': L('(Equilibrado)', '(Equilibrado)', '(Équilibré)', '(Ausgewogen)', '(Bilanciata)', '(バランス)'),
    '(Performance)': L('(Rendimiento)', '(Desempenho)', '(Performance)', '(Leistung)', '(Prestazioni)',
                       '(パフォーマンス)'),
    'Set in the launcher (Display: Render resolution); it applies when the game starts. Quality, Balanced and '
    'Performance render smaller and let the anti-aliasing (DLSS or FSR) rebuild the full size: Uncharted 3 only.': L(
        'Se ajusta en el launcher (Pantalla: Resolución de renderizado) y se aplica al iniciar el juego. Calidad, '
        'Equilibrado y Rendimiento renderizan más pequeño y dejan que el suavizado de bordes (DLSS o FSR) reconstruya '
        'el tamaño completo: solo Uncharted 3.',
        'Definido no launcher (Tela: Resolução de renderização); vale quando o jogo inicia. Qualidade, Equilibrado e '
        'Desempenho renderizam menor e deixam o antisserrilhamento (DLSS ou FSR) reconstruir o tamanho completo: só '
        'Uncharted 3.',
        'Se règle dans le launcher (Affichage : Résolution de rendu) et s’applique au démarrage du jeu. Qualité, '
        'Équilibré et Performance rendent plus petit et laissent l’anticrénelage (DLSS ou FSR) reconstruire la taille '
        'réelle : Uncharted 3 uniquement.',
        'Wird im Launcher eingestellt (Anzeige: Renderauflösung) und gilt ab dem Spielstart. Qualität, Ausgewogen und '
        'Leistung rendern kleiner und lassen die Kantenglättung (DLSS oder FSR) die volle Größe rekonstruieren: nur '
        'Uncharted 3.',
        "Si imposta nel launcher (Schermo: Risoluzione di rendering) e vale all'avvio del gioco. Qualità, Bilanciata e "
        "Prestazioni renderizzano più in piccolo e lasciano che l'antialiasing (DLSS o FSR) ricostruisca la "
        "dimensione piena: solo Uncharted 3.",
        'ランチャーで設定します(画面: レンダリング解像度)。ゲーム起動時に適用されます。クオリティ、バランス、'
        'パフォーマンスは小さく描画し、アンチエイリアス(DLSS または FSR)でフルサイズに再構築します。Uncharted 3 のみ。'),
    "Off (the game's own)": L('Desactivado (el del juego)', 'Desligado (o do jogo)', 'Désactivé (celui du jeu)',
                              'Aus (das des Spiels)', 'Disattivo (quello del gioco)', 'オフ(ゲーム本来)'),
    'Anti-aliasing': L('Suavizado de bordes', 'Antisserrilhamento', 'Anticrénelage', 'Kantenglättung',
                       'Antialiasing', 'アンチエイリアス'),
    '— not supported by this graphics card': L(
        '— no compatible con esta tarjeta gráfica', '— não suportado por esta placa de vídeo',
        '— non pris en charge par cette carte graphique', '— von dieser Grafikkarte nicht unterstützt',
        '— non supportato da questa scheda video', '— このグラフィックカードでは非対応'),
    '— after restarting the game': L(
        '— tras reiniciar el juego', '— depois de reiniciar o jogo', '— après le redémarrage du jeu',
        '— nach einem Neustart des Spiels', '— dopo il riavvio del gioco', '— ゲームの再起動後'),
    '%s: applies after restarting the game': L(
        '%s: se aplica tras reiniciar el juego', '%s: vale depois de reiniciar o jogo',
        '%s : s’applique après le redémarrage du jeu', '%s: gilt nach einem Neustart des Spiels',
        '%s: vale dopo il riavvio del gioco', '%s: ゲームの再起動後に適用されます'),
    "It takes the picture at another point of the frame (before or after the game's effects) than the "
    'anti-aliasing this session started with; the game is set up for that when it starts.': L(
        'Toma la imagen en otro punto del fotograma (antes o después de los efectos del juego) que el suavizado '
        'con el que empezó esta sesión; el juego se prepara para ello al iniciarse.',
        'Usa a imagem em outro ponto do quadro (antes ou depois dos efeitos do jogo) que o antisserrilhamento com '
        'que esta sessão começou; o jogo é preparado para isso ao iniciar.',
        'Il prend l’image à un autre moment de la trame (avant ou après les effets du jeu) que l’anticrénelage '
        'avec lequel cette session a démarré ; le jeu y est préparé à son lancement.',
        'Sie nimmt das Bild an einer anderen Stelle des Frames (vor oder nach den Effekten des Spiels) als die '
        'Kantenglättung, mit der diese Sitzung gestartet wurde; darauf wird das Spiel beim Start eingestellt.',
        'Prende l’immagine in un altro punto del fotogramma (prima o dopo gli effetti del gioco) rispetto '
        'all’antialiasing con cui è iniziata questa sessione; il gioco viene preparato per questo all’avvio.',
        '起動時のアンチエイリアスとは、フレーム内で映像を使う位置(ゲームのエフェクトの前または後)が同じでは'
        'ありません。ゲームは起動時にそれに合わせて設定されます。'),
    'FSR 4 unavailable: %s': L('FSR 4 no disponible: %s', 'FSR 4 indisponível: %s', 'FSR 4 indisponible : %s',
                               'FSR 4 nicht verfügbar: %s', 'FSR 4 non disponibile: %s', 'FSR 4 は利用できません: %s'),
    'The mode selected above is active. FSR 4 can be selected again.': L(
        'El modo elegido arriba está activo. FSR 4 se puede volver a elegir.',
        'O modo escolhido acima está ativo. O FSR 4 pode ser escolhido de novo.',
        'Le mode choisi ci-dessus est actif. FSR 4 peut être choisi à nouveau.',
        'Der oben gewählte Modus ist aktiv. FSR 4 kann wieder gewählt werden.',
        'La modalità scelta sopra è attiva. FSR 4 può essere scelto di nuovo.',
        '上で選んだモードが有効です。FSR 4 は再び選択できます。'),
    # Problems set elsewhere (bbport_settings.cpp, vk_frame_generation.cpp) and shown with T(problem).
    'GPU does not support the selected FSR 4 shaders; using FSR 3.1': L(
        'La GPU no admite los shaders de FSR 4 elegidos; se usa FSR 3.1',
        'A GPU não suporta os shaders do FSR 4 escolhidos; usando FSR 3.1',
        'Le GPU ne prend pas en charge les shaders FSR 4 choisis ; FSR 3.1 est utilisé',
        'Die GPU unterstützt die gewählten FSR-4-Shader nicht; FSR 3.1 wird verwendet',
        'La GPU non supporta gli shader FSR 4 scelti; si usa FSR 3.1',
        'GPU が選択した FSR 4 シェーダーに対応していないため、FSR 3.1 を使用します'),
    'DLSS Frame Generation needs a GeForce RTX 40 or newer': L(
        'DLSS Frame Generation necesita una GeForce RTX 40 o más reciente',
        'O DLSS Frame Generation precisa de uma GeForce RTX 40 ou mais recente',
        'DLSS Frame Generation nécessite une GeForce RTX 40 ou plus récente',
        'DLSS Frame Generation braucht eine GeForce RTX 40 oder neuer',
        'DLSS Frame Generation richiede una GeForce RTX 40 o più recente',
        'DLSS フレーム生成には GeForce RTX 40 以降が必要です'),
    'Smooths edges and keeps the picture stable from frame to frame; with an upscaled render resolution it also '
    'rebuilds the full size. DLSS needs a GeForce RTX card.': L(
        'Suaviza los bordes y mantiene la imagen estable de un cuadro a otro; con una resolución de renderizado '
        'reescalada también reconstruye el tamaño completo. DLSS necesita una tarjeta GeForce RTX.',
        'Suaviza as bordas e mantém a imagem estável de um quadro para o outro; com uma resolução de renderização '
        'reduzida também reconstrói o tamanho completo. O DLSS precisa de uma placa GeForce RTX.',
        'Lisse les bords et garde l’image stable d’une image à l’autre ; avec une résolution de rendu mise à '
        'l’échelle, il reconstruit aussi la taille réelle. DLSS nécessite une carte GeForce RTX.',
        'Glättet Kanten und hält das Bild von Frame zu Frame stabil; mit hochskalierter Renderauflösung rekonstruiert '
        'sie auch die volle Größe. DLSS braucht eine GeForce-RTX-Karte.',
        "Smussa i bordi e mantiene l'immagine stabile da un fotogramma all'altro; con una risoluzione di rendering "
        "ridotta ricostruisce anche la dimensione piena. DLSS richiede una scheda GeForce RTX.",
        'エッジを滑らかにし、フレーム間で画像を安定させます。アップスケールするレンダリング解像度では'
        'フルサイズへの再構築も行います。DLSS には GeForce RTX カードが必要です。'),
    'Sharpness': L('Intensidad de nitidez', 'Intensidade da nitidez', 'Intensité de la netteté', 'Schärfestärke',
                   'Intensità della nitidezza', 'シャープの強さ'),
    "Sharpens the anti-aliased picture (AMD RCAS, also with DLSS). 0 is off; the launcher's Low, Medium and High are "
    "0.2, 0.4 and 0.7. Ctrl+click to type a value.": L(
        'Aumenta la nitidez de la imagen suavizada (AMD RCAS, también con DLSS). 0 es desactivado; Bajo, Medio y Alto '
        'del launcher son 0.2, 0.4 y 0.7. Ctrl+clic para escribir un valor.',
        'Deixa mais nítida a imagem suavizada (AMD RCAS, também com DLSS). 0 é desligado; Baixo, Médio e Alto do '
        'launcher são 0.2, 0.4 e 0.7. Ctrl+clique para digitar um valor.',
        'Accentue la netteté de l’image lissée (AMD RCAS, aussi avec DLSS). 0 = désactivé ; Faible, Moyen et Élevé du '
        'launcher valent 0.2, 0.4 et 0.7. Ctrl+clic pour saisir une valeur.',
        'Schärft das geglättete Bild (AMD RCAS, auch mit DLSS). 0 ist aus; Niedrig, Mittel und Hoch im Launcher sind '
        '0.2, 0.4 und 0.7. Strg+Klick, um einen Wert einzugeben.',
        "Rende più nitida l'immagine con antialiasing (AMD RCAS, anche con DLSS). 0 è disattivo; Bassa, Media e Alta "
        "del launcher sono 0.2, 0.4 e 0.7. Ctrl+clic per digitare un valore.",
        'アンチエイリアス後の画像をシャープにします(AMD RCAS、DLSS でも有効)。0 でオフ。ランチャーの低・中・高は'
        ' 0.2、0.4、0.7 です。Ctrl+クリックで値を入力できます。'),
    'Frame generation': L('Generación de cuadros', 'Geração de quadros', 'Génération d’images', 'Frame-Generierung',
                          'Generazione fotogrammi', 'フレーム生成'),
    'Off': L('Desactivado', 'Desligado', 'Désactivé', 'Aus', 'Disattivo', 'オフ'),
    'FSR 3 (any graphics card)': L('FSR 3 (cualquier tarjeta gráfica)', 'FSR 3 (qualquer placa de vídeo)',
                                   'FSR 3 (toute carte graphique)', 'FSR 3 (jede Grafikkarte)',
                                   'FSR 3 (qualsiasi scheda video)', 'FSR 3 (すべてのグラフィックカード)'),
    'Multiplier': L('Multiplicador', 'Multiplicador', 'Multiplicateur', 'Multiplikator', 'Moltiplicatore', '倍率'),
    "Generated frames between the game's own: 60 FPS on screen becomes 120. Adds a little input latency; menus and "
    "cutscene videos are not generated. The launcher's Frame rate limit counts generated frames.": L(
        'Cuadros generados entre los del juego: 60 FPS en pantalla pasan a ser 120. Añade un poco de latencia de '
        'entrada; los menús y los vídeos de las cinemáticas no se generan. El Límite de cuadros por segundo del '
        'launcher cuenta los cuadros generados.',
        'Quadros gerados entre os do jogo: 60 FPS na tela viram 120. Adiciona um pouco de latência de entrada; menus '
        'e vídeos de cenas não são gerados. O Limite de quadros por segundo do launcher conta os quadros gerados.',
        'Des images générées entre celles du jeu : 60 FPS à l’écran deviennent 120. Ajoute un peu de latence ; les '
        'menus et les vidéos des cinématiques ne sont pas générés. La Limite d’images par seconde du launcher compte '
        'les images générées.',
        'Generierte Frames zwischen denen des Spiels: Aus 60 FPS auf dem Bildschirm werden 120. Erhöht die '
        'Eingabelatenz etwas; Menüs und Zwischensequenz-Videos werden nicht generiert. Die Bildratenbegrenzung des '
        'Launchers zählt generierte Frames mit.',
        "Fotogrammi generati tra quelli del gioco: 60 FPS a schermo diventano 120. Aggiunge un po' di latenza di "
        "input; menu e video dei filmati non vengono generati. Il Limite fotogrammi del launcher conta i fotogrammi "
        "generati.",
        'ゲーム本来のフレームの間にフレームを生成します。画面上の 60 FPS が 120 になります。入力遅延が少し増えます。'
        'メニューとカットシーンの動画は生成されません。ランチャーのフレームレート上限は生成フレームも数えます。'),
    'Mouse': L('Ratón', 'Mouse', 'Souris', 'Maus', 'Mouse', 'マウス'),
    'Mouse sensitivity': L('Sensibilidad del ratón', 'Sensibilidade do mouse', 'Sensibilité de la souris',
                           'Mausempfindlichkeit', 'Sensibilità del mouse', 'マウス感度'),
    'Aiming sensitivity': L('Sensibilidad al apuntar', 'Sensibilidade ao mirar', 'Sensibilité en visée',
                            'Empfindlichkeit beim Zielen', 'Sensibilità in mira', '照準時の感度'),
    'Vertical sensitivity': L('Sensibilidad vertical', 'Sensibilidade vertical', 'Sensibilité verticale',
                              'Vertikale Empfindlichkeit', 'Sensibilità verticale', '縦方向の感度'),
    'Aiming: times the mouse sensitivity while aiming (1.00 the same as looking around). Vertical: times it for '
    'up and down. Ctrl+click to type a value.': L(
        'Al apuntar: multiplica la sensibilidad del ratón mientras apuntas (1.00 igual que al mirar alrededor). '
        'Vertical: la multiplica para arriba y abajo. Ctrl+clic para escribir un valor.',
        'Ao mirar: multiplica a sensibilidade do mouse enquanto você mira (1.00 igual a olhar ao redor). Vertical: '
        'multiplica para cima e para baixo. Ctrl+clique para digitar um valor.',
        'En visée : multiplie la sensibilité de la souris pendant la visée (1.00 = comme pour regarder autour). '
        'Verticale : la multiplie pour le haut et le bas. Ctrl+clic pour saisir une valeur.',
        'Beim Zielen: Faktor auf die Mausempfindlichkeit beim Zielen (1.00 wie beim Umsehen). Vertikal: Faktor für '
        'oben und unten. Strg+Klick, um einen Wert einzugeben.',
        'In mira: moltiplica la sensibilità del mouse mentre miri (1.00 come quando ti guardi intorno). Verticale: '
        'la moltiplica per su e giù. Ctrl+clic per digitare un valore.',
        '照準時：照準中のマウス感度の倍率です(1.00 で見回すときと同じ)。縦方向：上下の動きの倍率です。'
        'Ctrl+クリックで値を入力できます。'),
    'Other': L('Otros', 'Outros', 'Autres', 'Sonstiges', 'Altro', 'その他'),
    'FPS counter in the corner': L('Contador de FPS en la esquina', 'Contador de FPS no canto',
                                   'Compteur de FPS dans le coin', 'FPS-Zähler in der Ecke',
                                   "Contatore FPS nell'angolo", '画面隅に FPS カウンター'),
    'Frame time graph': L('Gráfico de tiempos de cuadro', 'Gráfico de tempo de quadro', 'Graphique des temps d’image',
                          'Frametime-Diagramm', 'Grafico dei tempi dei fotogrammi', 'フレームタイムのグラフ'),
    'Full performance panel': L('Panel de rendimiento completo', 'Painel de desempenho completo',
                                'Panneau de performances complet', 'Volle Leistungsanzeige',
                                'Pannello prestazioni completo', 'パフォーマンスのフル表示'),
    'Corner': L('Esquina', 'Canto', 'Coin', 'Ecke', 'Angolo', '表示位置'),
    'Top left': L('Arriba a la izquierda', 'Em cima à esquerda', 'En haut à gauche', 'Oben links',
                  'In alto a sinistra', '左上'),
    'Top right': L('Arriba a la derecha', 'Em cima à direita', 'En haut à droite', 'Oben rechts',
                   'In alto a destra', '右上'),
    'Bottom left': L('Abajo a la izquierda', 'Embaixo à esquerda', 'En bas à gauche', 'Unten links',
                     'In basso a sinistra', '左下'),
    'Bottom right': L('Abajo a la derecha', 'Embaixo à direita', 'En bas à droite', 'Unten rechts',
                      'In basso a destra', '右下'),
    "The counter: the game's own frames (FPS and frame time); below, the anti-aliasing, the render size (Q, B, P: "
    "Quality, Balanced, Performance) and with frame generation FG, the frames on screen. The full panel adds the 1% "
    "and 0.1% lows, a graph of the game's frame times (a spike is a hitch), the processor, memory and graphics card, "
    "and the engine's own timings.": L(
        'El contador: los cuadros del propio juego (FPS y tiempo de cuadro); debajo, el suavizado de bordes, el '
        'tamaño de renderizado (Q, B, P: Calidad, Equilibrado, Rendimiento) y, con generación de cuadros, FG y los '
        'cuadros en pantalla. El panel completo añade los mínimos del 1% y del 0,1%, un gráfico de los tiempos de '
        'cuadro del juego (un pico es un tirón), el procesador, la memoria y la tarjeta gráfica, y los tiempos '
        'propios del motor.',
        'O contador: os quadros do próprio jogo (FPS e tempo de quadro); abaixo, o antisserrilhamento, o tamanho de '
        'renderização (Q, B, P: Qualidade, Equilibrado, Desempenho) e, com geração de quadros, FG e os quadros na '
        'tela. O painel completo acrescenta os mínimos de 1% e de 0,1%, um gráfico dos tempos de quadro do jogo (um '
        'pico é um engasgo), o processador, a memória e a placa de vídeo, e os tempos próprios do motor.',
        'Le compteur : les images du jeu lui-même (FPS et temps d’image) ; en dessous, l’anticrénelage, la taille de '
        'rendu (Q, B, P : Qualité, Équilibré, Performance) et, avec la génération d’images, FG et les images à '
        'l’écran. Le panneau complet ajoute les minimums à 1% et à 0,1%, un graphique des temps d’image du jeu (un '
        'pic est une saccade), le processeur, la mémoire et la carte graphique, ainsi que les mesures propres au '
        'moteur.',
        'Der Zähler: die Frames des Spiels selbst (FPS und Frametime); darunter die Kantenglättung, die Rendergröße '
        '(Q, B, P: Qualität, Ausgewogen, Leistung) und mit Frame-Generierung FG und die Frames auf dem Bildschirm. '
        'Die volle Anzeige ergänzt die Tiefstwerte (1% und 0,1%), ein Diagramm der Frametimes des Spiels (eine '
        'Spitze ist ein Ruckler), Prozessor, Arbeitsspeicher und Grafikkarte sowie die eigenen Zeitmessungen der '
        'Engine.',
        "Il contatore: i fotogrammi del gioco stesso (FPS e tempo per fotogramma); sotto, l'antialiasing, la "
        "dimensione di rendering (Q, B, P: Qualità, Bilanciata, Prestazioni) e, con la generazione fotogrammi, FG e i "
        "fotogrammi a schermo. Il pannello completo aggiunge i minimi dell'1% e dello 0,1%, un grafico dei tempi dei "
        "fotogrammi del gioco (un picco è uno scatto), il processore, la memoria e la scheda grafica, e i tempi "
        "propri del motore.",
        'カウンター: ゲーム本来のフレーム(FPS とフレームタイム)。その下: アンチエイリアス、レンダリングサイズ'
        '(Q、B、P: クオリティ、バランス、パフォーマンス)、フレーム生成時は FG と画面上のフレーム数。'
        'フル表示では 1% と 0.1% の最も遅いフレーム、ゲームのフレームタイムのグラフ(突き出た山はカクつきです)、'
        'CPU、メモリ、GPU、エンジンの時間も表示します。'),
    'Developer options': L('Opciones de desarrollador', 'Opções de desenvolvedor', 'Options de développement',
                           'Entwickleroptionen', 'Opzioni sviluppatore', '開発者向けオプション'),
    'Sub-pixel jitter': L('Jitter de subpíxel', 'Jitter de subpixel', 'Jitter sous-pixel', 'Subpixel-Jitter',
                          'Jitter sub-pixel', 'サブピクセルジッター'),
    'Each frame the scene shifts by a fraction of a pixel and the anti-aliasing gathers detail from several frames. '
    'Off: smoothing from the history only.': L(
        'En cada cuadro la escena se desplaza una fracción de píxel y el suavizado de bordes reúne detalle de varios '
        'cuadros. Desactivado: solo suavizado a partir del historial.',
        'A cada quadro a cena se desloca uma fração de pixel e o antisserrilhamento reúne detalhes de vários quadros. '
        'Desligado: suavização só a partir do histórico.',
        'À chaque image, la scène se décale d’une fraction de pixel et l’anticrénelage rassemble les détails de '
        'plusieurs images. Désactivé : lissage à partir de l’historique seulement.',
        'In jedem Frame verschiebt sich die Szene um einen Bruchteil eines Pixels, und die Kantenglättung sammelt '
        'Details aus mehreren Frames. Aus: Glättung nur aus dem Verlauf.',
        "A ogni fotogramma la scena si sposta di una frazione di pixel e l'antialiasing raccoglie dettagli da più "
        "fotogrammi. Disattivo: smussatura solo dalla cronologia.",
        'フレームごとにシーンを 1 ピクセル未満ずらし、アンチエイリアスが複数のフレームから細部を集めます。'
        'オフ: 履歴だけで滑らかにします。'),
    'Sharpening pass': L('Pase de nitidez', 'Passo de nitidez', 'Passe de netteté', 'Schärfungsdurchgang',
                         'Passaggio di nitidezza', 'シャープネス処理'),
    'FSR 4: auto exposure': L('FSR 4: exposición automática', 'FSR 4: exposição automática',
                              'FSR 4 : exposition automatique', 'FSR 4: automatische Belichtung',
                              'FSR 4: esposizione automatica', 'FSR 4: 自動露出'),
    'FSR 4: inverted jitter sign': L('FSR 4: signo del jitter invertido', 'FSR 4: sinal do jitter invertido',
                                     'FSR 4 : signe du jitter inversé', 'FSR 4: Jitter-Vorzeichen umgekehrt',
                                     'FSR 4: segno del jitter invertito', 'FSR 4: ジッターの符号を反転'),
    'Reactive mask': L('Máscara reactiva', 'Máscara reativa', 'Masque réactif', 'Reaktive Maske', 'Maschera reattiva',
                       'リアクティブマスク'),
    'Marks transparent effects (particles, haze) so the upscaler relies less on past frames: fewer trails behind '
    'effects, more shimmer under them.': L(
        'Marca los efectos transparentes (partículas, neblina) para que el reescalador dependa menos de los cuadros '
        'anteriores: menos estelas tras los efectos, más parpadeo bajo ellos.',
        'Marca efeitos transparentes (partículas, névoa) para o upscaler depender menos dos quadros anteriores: menos '
        'rastros atrás dos efeitos, mais cintilação sob eles.',
        'Marque les effets transparents (particules, brume) pour que l’upscaler s’appuie moins sur les images '
        'passées : moins de traînées derrière les effets, plus de scintillement dessous.',
        'Markiert transparente Effekte (Partikel, Dunst), damit sich der Upscaler weniger auf frühere Frames stützt: '
        'weniger Schlieren hinter Effekten, mehr Flimmern darunter.',
        "Segna gli effetti trasparenti (particelle, foschia) così l'upscaler si affida meno ai fotogrammi passati: "
        "meno scie dietro gli effetti, più sfarfallio sotto.",
        '透明なエフェクト(パーティクル、もや)をマークし、アップスケーラーが過去のフレームに頼りすぎないように'
        'します。エフェクトの残像は減り、その下のちらつきは増えます。'),
    'Mask scale': L('Escala de la máscara', 'Escala da máscara', 'Échelle du masque', 'Maskenskalierung',
                    'Scala della maschera', 'マスクの倍率'),
    'Mask threshold': L('Umbral de la máscara', 'Limiar da máscara', 'Seuil du masque', 'Maskenschwelle',
                        'Soglia della maschera', 'マスクのしきい値'),
    'Mask maximum': L('Máximo de la máscara', 'Máximo da máscara', 'Maximum du masque', 'Maskenmaximum',
                      'Massimo della maschera', 'マスクの最大値'),
    'Show the mask': L('Mostrar la máscara', 'Mostrar a máscara', 'Afficher le masque', 'Maske anzeigen',
                       'Mostra la maschera', 'マスクを表示'),
    'Character motion vectors': L('Vectores de movimiento de personajes', 'Vetores de movimento dos personagens',
                                  'Vecteurs de mouvement des personnages', 'Bewegungsvektoren für Figuren',
                                  'Vettori di movimento dei personaggi', 'キャラクターのモーションベクター'),
    'Exact vectors for animated objects (applies after restarting the game).': L(
        'Vectores exactos para los objetos animados (se aplica tras reiniciar el juego).',
        'Vetores exatos para objetos animados (vale depois de reiniciar o jogo).',
        'Vecteurs exacts pour les objets animés (s’applique après le redémarrage du jeu).',
        'Exakte Vektoren für animierte Objekte (gilt nach einem Neustart des Spiels).',
        'Vettori esatti per gli oggetti animati (vale dopo il riavvio del gioco).',
        'アニメーションするオブジェクトの正確なベクター(ゲームの再起動後に適用)。'),
    'Show the motion vectors': L('Mostrar los vectores de movimiento', 'Mostrar os vetores de movimento',
                                 'Afficher les vecteurs de mouvement', 'Bewegungsvektoren anzeigen',
                                 'Mostra i vettori di movimento', 'モーションベクターを表示'),
    'Red/green: horizontal/vertical motion (8 pixels = full brightness); blue: an exact object vector.': L(
        'Rojo/verde: movimiento horizontal/vertical (8 píxeles = brillo máximo); azul: un vector exacto de objeto.',
        'Vermelho/verde: movimento horizontal/vertical (8 pixels = brilho máximo); azul: um vetor exato de objeto.',
        'Rouge/vert : mouvement horizontal/vertical (8 pixels = luminosité maximale) ; bleu : un vecteur d’objet '
        'exact.',
        'Rot/Grün: horizontale/vertikale Bewegung (8 Pixel = volle Helligkeit); Blau: ein exakter Objektvektor.',
        'Rosso/verde: movimento orizzontale/verticale (8 pixel = luminosità piena); blu: un vettore esatto di un '
        'oggetto.',
        '赤/緑: 水平/垂直方向の動き(8 ピクセルで最大の明るさ)。青: オブジェクトの正確なベクター。'),
    'Changes apply after restarting the game': L(
        'Los cambios se aplican tras reiniciar el juego', 'As mudanças valem depois de reiniciar o jogo',
        'Les changements s’appliquent après le redémarrage du jeu', 'Änderungen gelten nach einem Neustart des Spiels',
        'Le modifiche valgono dopo il riavvio del gioco', '変更はゲームの再起動後に適用されます'),
    'Apply and restart the game': L('Aplicar y reiniciar el juego', 'Aplicar e reiniciar o jogo',
                                    'Appliquer et redémarrer le jeu', 'Übernehmen und Spiel neu starten',
                                    'Applica e riavvia il gioco', '適用してゲームを再起動'),
    'Checkpoints': L('Puntos de control', 'Checkpoints', 'Points de contrôle', 'Checkpoints', 'Checkpoint',
                     'チェックポイント'),
    'Save slots': L('Ranuras de guardado', 'Slots de salvamento', 'Emplacements de sauvegarde', 'Speicherplätze',
                    'Slot di salvataggio', 'セーブスロット'),
    'Close': L('Cerrar', 'Fechar', 'Fermer', 'Schließen', 'Chiudi', '閉じる'),
    'Cancel': L('Cancelar', 'Cancelar', 'Annuler', 'Abbrechen', 'Annulla', 'キャンセル'),
    'Yes': L('Sí', 'Sim', 'Oui', 'Ja', 'Sì', 'はい'),

    # ---- Checkpoints page ----------------------------------------------------------------------------------------
    'Done.': L('Hecho.', 'Pronto.', 'Terminé.', 'Erledigt.', 'Fatto.', '完了しました。'),
    'This checkpoint is not in this release of the game.': L(
        'Este punto de control no existe en esta versión del juego.',
        'Este checkpoint não existe nesta versão do jogo.',
        'Ce point de contrôle n’existe pas dans cette version du jeu.',
        'Diesen Checkpoint gibt es in dieser Version des Spiels nicht.',
        'Questo checkpoint non esiste in questa versione del gioco.',
        'このチェックポイントはこのバージョンのゲームにはありません。'),
    'Checkpoint jumps do not work with this release of the game.': L(
        'Los saltos a puntos de control no funcionan con esta versión del juego.',
        'Os saltos para checkpoints não funcionam com esta versão do jogo.',
        'Les sauts vers un point de contrôle ne fonctionnent pas avec cette version du jeu.',
        'Checkpoint-Sprünge funktionieren mit dieser Version des Spiels nicht.',
        'I salti ai checkpoint non funzionano con questa versione del gioco.',
        'このバージョンのゲームではチェックポイントへのジャンプは使えません。'),
    'Checkpoint jumps are not available for this release of the game.': L(
        'Los saltos a puntos de control no están disponibles para esta versión del juego.',
        'Os saltos para checkpoints não estão disponíveis para esta versão do jogo.',
        'Les sauts vers un point de contrôle ne sont pas disponibles pour cette version du jeu.',
        'Checkpoint-Sprünge sind für diese Version des Spiels nicht verfügbar.',
        'I salti ai checkpoint non sono disponibili per questa versione del gioco.',
        'このバージョンのゲームではチェックポイントへのジャンプは利用できません。'),
    'Now: %s': L('Ahora: %s', 'Agora: %s', 'Actuellement : %s', 'Jetzt: %s', 'Ora: %s', '現在: %s'),
    'Practice mode: the game saves to a practice copy until you restart it. Your own games are not touched.': L(
        'Modo práctica: el juego guarda en una copia de práctica hasta que lo reinicies. Tus partidas no se tocan.',
        'Modo de treino: o jogo salva em uma cópia de treino até você reiniciá-lo. Seus jogos não são alterados.',
        'Mode entraînement : le jeu sauvegarde dans une copie d’entraînement jusqu’à ce que vous le redémarriez. Vos '
        'parties ne sont pas modifiées.',
        'Übungsmodus: Das Spiel speichert in eine Übungskopie, bis du es neu startest. Deine Spiele bleiben unberührt.',
        'Modalità pratica: il gioco salva su una copia di pratica finché non lo riavvii. Le tue partite non vengono '
        'toccate.',
        '練習モード: ゲームを再起動するまで、ゲームは練習用コピーにセーブします。あなたのゲームは変更されません。'),
    'Keep this progress': L('Conservar este progreso', 'Manter este progresso', 'Garder cette progression',
                            'Diesen Fortschritt behalten', 'Mantieni questi progressi', 'この進行状況を残す'),
    'To carry on from here for real (for example past a place that does not work): the practice save becomes a new '
    'game of its own, next to your other games, and the game restarts with Continue there. Your other games stay as '
    'they are.': L(
        'Para seguir desde aquí de verdad (por ejemplo, tras un punto que no funciona): la partida de práctica pasa a '
        'ser una partida nueva, junto a tus otras partidas, y el juego se reinicia con Continuar ahí. Tus otras '
        'partidas se quedan como están.',
        'Para continuar daqui de verdade (por exemplo, depois de um trecho que não funciona): o jogo salvo de treino '
        'vira um jogo novo, ao lado dos seus outros jogos, e o jogo reinicia com Continuar ali. Seus outros jogos '
        'ficam como estão.',
        'Pour continuer d’ici pour de bon (par exemple après un passage qui ne fonctionne pas) : la sauvegarde '
        'd’entraînement devient une nouvelle partie, à côté de vos autres parties, et le jeu redémarre avec Continuer '
        'là. Vos autres parties restent telles quelles.',
        'Um von hier aus wirklich weiterzuspielen (etwa hinter einer Stelle, die nicht funktioniert): Der '
        'Übungsspielstand wird ein eigenes neues Spiel neben deinen anderen Spielen, und das Spiel startet neu mit '
        'Fortsetzen dort. Deine anderen Spiele bleiben, wie sie sind.',
        "Per proseguire davvero da qui (ad esempio oltre un punto che non funziona): il salvataggio di pratica diventa "
        "una nuova partita, accanto alle tue altre partite, e il gioco si riavvia con Continua da lì. Le tue altre "
        "partite restano come sono.",
        'ここから本当に続ける場合(うまく動かない場所を越えた後など): 練習用セーブが、ほかのゲームとは別の新しい'
        'ゲームになり、ゲームが再起動してコンティニューはそこから始まります。ほかのゲームはそのままです。'),
    'Keep the practice save as a new game? The game restarts and Continue starts there. Your other games stay as '
    'they are.': L(
        '¿Conservar la partida de práctica como una partida nueva? El juego se reinicia y Continuar empieza ahí. Tus '
        'otras partidas se quedan como están.',
        'Manter o jogo salvo de treino como um jogo novo? O jogo reinicia e Continuar começa ali. Seus outros jogos '
        'ficam como estão.',
        'Garder la sauvegarde d’entraînement comme nouvelle partie ? Le jeu redémarre et Continuer reprend là. Vos '
        'autres parties restent telles quelles.',
        'Den Übungsspielstand als neues Spiel behalten? Das Spiel startet neu und Fortsetzen beginnt dort. Deine '
        'anderen Spiele bleiben, wie sie sind.',
        "Mantenere il salvataggio di pratica come nuova partita? Il gioco si riavvia e Continua parte da lì. Le tue "
        "altre partite restano come sono.",
        '練習用セーブを新しいゲームとして残しますか？ゲームが再起動し、コンティニューはそこから始まります。'
        'ほかのゲームはそのままです。'),
    'Yes, keep it': L('Sí, conservarla', 'Sim, manter', 'Oui, la garder', 'Ja, behalten', 'Sì, mantienilo',
                      'はい、残します'),
    'Jumping turns on practice mode: until the game restarts, it saves to a practice copy, not to your own save.': L(
        'Saltar activa el modo práctica: hasta que el juego se reinicie, guarda en una copia de práctica, no en tu '
        'partida.',
        'Saltar ativa o modo de treino: até o jogo reiniciar, ele salva em uma cópia de treino, não no seu jogo salvo.',
        'Un saut active le mode entraînement : jusqu’au redémarrage du jeu, il sauvegarde dans une copie '
        'd’entraînement, pas dans votre sauvegarde.',
        'Ein Sprung schaltet den Übungsmodus ein: Bis das Spiel neu startet, speichert es in eine Übungskopie, nicht '
        'in deinen Spielstand.',
        'Saltare attiva la modalità pratica: finché il gioco non si riavvia, salva su una copia di pratica, non sul '
        'tuo salvataggio.',
        'ジャンプすると練習モードになります。ゲームを再起動するまで、セーブはあなたのセーブデータではなく'
        '練習用コピーに保存されます。'),
    'Chapter': L('Capítulo', 'Capítulo', 'Chapitre', 'Kapitel', 'Capitolo', 'チャプター'),
    '(now)': L('(ahora)', '(agora)', '(actuel)', '(jetzt)', '(ora)', '(現在)'),
    'Go there': L('Ir allí', 'Ir para lá', 'Y aller', 'Dorthin springen', 'Vai lì', 'ジャンプ'),
    'Or double-click a checkpoint in the list, or press A (Cross) twice on it.': L(
        'O haz doble clic en un punto de control de la lista, o pulsa A (Cruz) dos veces sobre él.',
        'Ou clique duas vezes em um checkpoint da lista, ou pressione A (Cruz) duas vezes nele.',
        'Ou double-cliquez sur un point de contrôle de la liste, ou appuyez deux fois sur A (Croix) dessus.',
        'Oder doppelklicke auf einen Checkpoint in der Liste, oder drücke A (Kreuz) zweimal darauf.',
        'Oppure fai doppio clic su un checkpoint nella lista, o premi A (Croce) due volte su di esso.',
        'またはリストのチェックポイントをダブルクリックするか、コントローラーのAボタン（PlayStationではバツ）を2回続けて押します。'),

    # ---- Save slots page -----------------------------------------------------------------------------------------
    'Story save': L('Partida de la historia', 'Jogo salvo da história', 'Sauvegarde de l’histoire',
                    'Story-Spielstand', 'Salvataggio della storia', 'ストーリーセーブ'),
    "Starts with the game's next save.": L(
        'Empieza la próxima vez que el juego guarde.', 'Começa no próximo salvamento do jogo.',
        'Commence à la prochaine sauvegarde du jeu.', 'Beginnt mit dem nächsten Speichern des Spiels.',
        'Inizia con il prossimo salvataggio del gioco.', 'ゲームが次にセーブしたときに始まります。'),
    'Your save has moved away from your story (Chapter Select or a new game). The story save stays here until you '
    'load it, or make the current save your story save to keep the change.': L(
        'Tu partida se ha separado de tu historia (Selección de capítulo o una partida nueva). La partida de la '
        'historia se queda aquí hasta que la cargues; o convierte la partida actual en tu partida de la historia para '
        'conservar el cambio.',
        'Seu jogo salvo se afastou da sua história (Seleção de capítulo ou um novo jogo). O jogo salvo da história '
        'fica aqui até você carregá-lo; ou torne o jogo salvo atual o seu jogo salvo da história para manter a '
        'mudança.',
        'Votre sauvegarde s’est éloignée de votre histoire (Sélection du chapitre ou nouvelle partie). La sauvegarde '
        'de l’histoire reste ici jusqu’à ce que vous la chargiez ; ou faites de la sauvegarde actuelle votre '
        'sauvegarde de l’histoire pour garder le changement.',
        'Dein Spielstand hat sich von deiner Story entfernt (Kapitelauswahl oder ein neues Spiel). Der '
        'Story-Spielstand bleibt hier, bis du ihn lädst – oder mach den aktuellen Spielstand zu deinem '
        'Story-Spielstand, um die Änderung zu behalten.',
        'Il tuo salvataggio si è allontanato dalla tua storia (Selezione capitolo o una nuova partita). Il '
        'salvataggio della storia resta qui finché non lo carichi; oppure rendi il salvataggio attuale il salvataggio '
        'della storia per mantenere il cambiamento.',
        'セーブデータがストーリーから外れました(チャプターセレクトまたはニューゲーム)。ストーリーセーブは'
        'ロードするまでここに残ります。変更を残すには、現在のセーブデータをストーリーセーブにしてください。'),
    'Follows your playthrough as you play on.': L(
        'Sigue tu partida mientras juegas.', 'Acompanha sua jornada enquanto você joga.',
        'Suit votre progression à mesure que vous jouez.', 'Folgt deinem Durchgang, während du weiterspielst.',
        'Segue la tua partita mentre giochi.', 'プレイを進めると、それに合わせて更新されます。'),
    'Load story save': L('Cargar partida de la historia', 'Carregar jogo salvo da história',
                         'Charger la sauvegarde de l’histoire', 'Story-Spielstand laden',
                         'Carica il salvataggio della storia', 'ストーリーセーブをロード'),
    'Make this my story save': L('Usar esta como partida de la historia', 'Tornar este o jogo salvo da história',
                                 'En faire ma sauvegarde de l’histoire', 'Zu meinem Story-Spielstand machen',
                                 'Rendilo il salvataggio della storia', 'これをストーリーセーブにする'),
    'Use this after skipping ahead on purpose: the story save then follows your playthrough from where you are now.': L(
        'Úsalo después de saltar adelante a propósito: la partida de la historia seguirá tu partida desde donde estás '
        'ahora.',
        'Use isto depois de avançar de propósito: o jogo salvo da história passa a acompanhar sua jornada a partir de '
        'onde você está agora.',
        'À utiliser après avoir avancé exprès : la sauvegarde de l’histoire suit alors votre progression à partir '
        'd’où vous êtes.',
        'Nutze das, nachdem du absichtlich vorgesprungen bist: Der Story-Spielstand folgt deinem Durchgang dann ab '
        'hier.',
        'Usalo dopo essere andato avanti di proposito: il salvataggio della storia seguirà la tua partita da dove sei '
        'ora.',
        '意図的に先へ進んだ後に使います。ストーリーセーブは今いる場所から、プレイに合わせて更新されます。'),
    'Slots': L('Ranuras', 'Slots', 'Emplacements', 'Plätze', 'Slot', 'スロット'),
    'Save here': L('Guardar aquí', 'Salvar aqui', 'Sauvegarder ici', 'Hier speichern', 'Salva qui', 'ここにセーブ'),
    'Load': L('Cargar', 'Carregar', 'Charger', 'Laden', 'Carica', 'ロード'),
    'empty': L('vacía', 'vazio', 'vide', 'leer', 'vuoto', '空き'),
    'Before the last load: %s%s': L('Antes de la última carga: %s%s', 'Antes do último carregamento: %s%s',
                                    'Avant le dernier chargement : %s%s', 'Vor dem letzten Laden: %s%s',
                                    "Prima dell'ultimo caricamento: %s%s", '前回のロード前: %s%s'),
    'Replace what slot {} holds with your current save?': L(
        '¿Reemplazar lo que contiene la ranura {} por tu partida actual?',
        'Substituir o conteúdo do slot {} pelo seu jogo salvo atual?',
        'Remplacer le contenu de l’emplacement {} par votre sauvegarde actuelle ?',
        'Den Inhalt von Platz {} durch deinen aktuellen Spielstand ersetzen?',
        'Sostituire il contenuto dello slot {} con il tuo salvataggio attuale?',
        'スロット {} の内容を現在のセーブデータで上書きしますか？'),
    'Load the story save? The game restarts and Continue starts there. Your current save is kept as "Before the last '
    'load".': L(
        '¿Cargar la partida de la historia? El juego se reinicia y Continuar empieza ahí. Tu partida actual se '
        'conserva como “Antes de la última carga”.',
        'Carregar o jogo salvo da história? O jogo reinicia e Continuar começa ali. Seu jogo salvo atual fica como '
        '“Antes do último carregamento”.',
        'Charger la sauvegarde de l’histoire ? Le jeu redémarre et Continuer reprend là. Votre sauvegarde actuelle est '
        'conservée sous « Avant le dernier chargement ».',
        'Story-Spielstand laden? Das Spiel startet neu und Fortsetzen beginnt dort. Dein aktueller Spielstand bleibt '
        'als „Vor dem letzten Laden“ erhalten.',
        "Caricare il salvataggio della storia? Il gioco si riavvia e Continua parte da lì. Il salvataggio attuale "
        "resta come “Prima dell'ultimo caricamento”.",
        'ストーリーセーブをロードしますか？ゲームが再起動し、コンティニューはそこから始まります。'
        '現在のセーブデータは「前回のロード前」として残ります。'),
    'Load the save from before the last load? The game restarts and Continue starts there. Your current save is kept '
    'as "Before the last load".': L(
        '¿Cargar la partida de antes de la última carga? El juego se reinicia y Continuar empieza ahí. Tu partida '
        'actual se conserva como “Antes de la última carga”.',
        'Carregar o jogo salvo de antes do último carregamento? O jogo reinicia e Continuar começa ali. Seu jogo salvo '
        'atual fica como “Antes do último carregamento”.',
        'Charger la sauvegarde d’avant le dernier chargement ? Le jeu redémarre et Continuer reprend là. Votre '
        'sauvegarde actuelle est conservée sous « Avant le dernier chargement ».',
        'Den Spielstand von vor dem letzten Laden laden? Das Spiel startet neu und Fortsetzen beginnt dort. Dein '
        'aktueller Spielstand bleibt als „Vor dem letzten Laden“ erhalten.',
        "Caricare il salvataggio di prima dell'ultimo caricamento? Il gioco si riavvia e Continua parte da lì. Il "
        "salvataggio attuale resta come “Prima dell'ultimo caricamento”.",
        '前回のロード前のセーブデータをロードしますか？ゲームが再起動し、コンティニューはそこから始まります。'
        '現在のセーブデータは「前回のロード前」として残ります。'),
    'Load slot {}? The game restarts and Continue starts there. Your current save is kept as "Before the last '
    'load".': L(
        '¿Cargar la ranura {}? El juego se reinicia y Continuar empieza ahí. Tu partida actual se conserva como '
        '“Antes de la última carga”.',
        'Carregar o slot {}? O jogo reinicia e Continuar começa ali. Seu jogo salvo atual fica como “Antes do último '
        'carregamento”.',
        'Charger l’emplacement {} ? Le jeu redémarre et Continuer reprend là. Votre sauvegarde actuelle est conservée '
        'sous « Avant le dernier chargement ».',
        'Platz {} laden? Das Spiel startet neu und Fortsetzen beginnt dort. Dein aktueller Spielstand bleibt als „Vor '
        'dem letzten Laden“ erhalten.',
        "Caricare lo slot {}? Il gioco si riavvia e Continua parte da lì. Il salvataggio attuale resta come “Prima "
        "dell'ultimo caricamento”.",
        'スロット {} をロードしますか？ゲームが再起動し、コンティニューはそこから始まります。'
        '現在のセーブデータは「前回のロード前」として残ります。'),
    'Make your current save the story save?': L(
        '¿Convertir tu partida actual en la partida de la historia?',
        'Tornar seu jogo salvo atual o jogo salvo da história?',
        'Faire de votre sauvegarde actuelle la sauvegarde de l’histoire ?',
        'Deinen aktuellen Spielstand zum Story-Spielstand machen?',
        'Rendere il salvataggio attuale il salvataggio della storia?',
        '現在のセーブデータをストーリーセーブにしますか？'),
    "Copies of this game's campaign save (the one Continue loads). Treasures, unlocks and trophies are not "
    "changed.": L(
        'Copias de la partida de la campaña de este juego (la que carga Continuar). Los tesoros, desbloqueos y trofeos '
        'no cambian.',
        'Cópias do jogo salvo da campanha deste jogo (o que Continuar carrega). Tesouros, desbloqueios e troféus não '
        'são alterados.',
        'Copies de la sauvegarde de campagne de ce jeu (celle que charge Continuer). Les trésors, déblocages et '
        'trophées ne sont pas modifiés.',
        'Kopien des Kampagnen-Spielstands dieses Spiels (den Fortsetzen lädt). Schätze, Freischaltungen und Trophäen '
        'werden nicht verändert.',
        'Copie del salvataggio della campagna di questo gioco (quello caricato da Continua). Tesori, sbloccabili e '
        'trofei non vengono modificati.',
        'このゲームのキャンペーンのセーブデータ(コンティニューでロードされるもの)のコピーです。宝物、'
        'アンロック要素、トロフィーは変更されません。'),

    # ---- Messages (bbport_saves.cpp) and checkpoint descriptions ---------------------------------------------------
    'Save slots are only for Uncharted 1, 2 and 3.': L(
        'Las ranuras de guardado son solo para Uncharted 1, 2 y 3.',
        'Os slots de salvamento são só para Uncharted 1, 2 e 3.',
        'Les emplacements de sauvegarde ne concernent qu’Uncharted 1, 2 et 3.',
        'Speicherplätze gibt es nur für Uncharted 1, 2 und 3.',
        'Gli slot di salvataggio sono solo per Uncharted 1, 2 e 3.',
        'セーブスロットは Uncharted 1、2、3 専用です。'),
    'The game is saving: try again in a moment.': L(
        'El juego está guardando: inténtalo de nuevo en un momento.', 'O jogo está salvando: tente de novo em instantes.',
        'Le jeu sauvegarde : réessayez dans un instant.', 'Das Spiel speichert gerade: Versuch es gleich noch einmal.',
        'Il gioco sta salvando: riprova tra un momento.', 'ゲームがセーブ中です。少し待ってからもう一度お試しください。'),
    'There is no campaign save yet.': L(
        'Todavía no hay partida de la campaña.', 'Ainda não há jogo salvo da campanha.',
        'Il n’y a pas encore de sauvegarde de campagne.', 'Es gibt noch keinen Kampagnen-Spielstand.',
        "Non c'è ancora un salvataggio della campagna.", 'キャンペーンのセーブデータがまだありません。'),
    'Could not copy the save: {}': L(
        'No se pudo copiar la partida: {}', 'Não foi possível copiar o jogo salvo: {}',
        'Impossible de copier la sauvegarde : {}', 'Der Spielstand konnte nicht kopiert werden: {}',
        'Impossibile copiare il salvataggio: {}', 'セーブデータをコピーできませんでした: {}'),
    'Saved in slot {}.': L('Guardado en la ranura {}.', 'Salvo no slot {}.', 'Sauvegardé dans l’emplacement {}.',
                           'In Platz {} gespeichert.', 'Salvato nello slot {}.', 'スロット {} にセーブしました。'),
    'Saved.': L('Guardado.', 'Salvo.', 'Sauvegardé.', 'Gespeichert.', 'Salvato.', 'セーブしました。'),
    'This is now your story save.': L(
        'Ahora esta es tu partida de la historia.', 'Este agora é o seu jogo salvo da história.',
        'C’est maintenant votre sauvegarde de l’histoire.', 'Das ist jetzt dein Story-Spielstand.',
        'Ora questo è il tuo salvataggio della storia.', 'これがストーリーセーブになりました。'),
    'That slot is empty.': L('Esa ranura está vacía.', 'Esse slot está vazio.', 'Cet emplacement est vide.',
                             'Dieser Platz ist leer.', 'Quello slot è vuoto.', 'そのスロットは空です。'),
    'Could not write the load request.': L(
        'No se pudo escribir la solicitud de carga.', 'Não foi possível gravar o pedido de carregamento.',
        'Impossible d’écrire la demande de chargement.', 'Die Ladeanforderung konnte nicht geschrieben werden.',
        'Impossibile scrivere la richiesta di caricamento.', 'ロードの要求を書き込めませんでした。'),
    'Practice mode is only for Uncharted 1, 2 and 3.': L(
        'El modo práctica es solo para Uncharted 1, 2 y 3.', 'O modo de treino é só para Uncharted 1, 2 e 3.',
        'Le mode entraînement ne concerne qu’Uncharted 1, 2 et 3.', 'Den Übungsmodus gibt es nur für Uncharted 1, 2 und 3.',
        'La modalità pratica è solo per Uncharted 1, 2 e 3.', '練習モードは Uncharted 1、2、3 専用です。'),
    'Could not start practice mode: {}': L(
        'No se pudo iniciar el modo práctica: {}', 'Não foi possível iniciar o modo de treino: {}',
        'Impossible de lancer le mode entraînement : {}', 'Der Übungsmodus konnte nicht gestartet werden: {}',
        'Impossibile avviare la modalità pratica: {}', '練習モードを開始できませんでした: {}'),
    'Going to {}...': L('Yendo a {}...', 'Indo para {}...', 'Direction {}...', 'Springe zu {}...', 'Vado a {}...',
                        '{} へ移動中...'),
    'Nothing to save yet: the game has not saved since the jump.': L(
        'Aún no hay nada que guardar: el juego no ha guardado desde el salto.',
        'Ainda não há nada para salvar: o jogo não salvou desde o salto.',
        'Rien à sauvegarder pour l’instant : le jeu n’a pas sauvegardé depuis le saut.',
        'Noch nichts zu speichern: Das Spiel hat seit dem Sprung nicht gespeichert.',
        'Ancora niente da salvare: il gioco non ha salvato dopo il salto.',
        'まだセーブするものがありません。ジャンプ後にゲームがセーブしていません。'),
    'Nothing to keep yet: the game has not saved since the jump.': L(
        'Aún no hay nada que conservar: el juego no ha guardado desde el salto.',
        'Ainda não há nada para manter: o jogo não salvou desde o salto.',
        'Rien à garder pour l’instant : le jeu n’a pas sauvegardé depuis le saut.',
        'Noch nichts zu behalten: Das Spiel hat seit dem Sprung nicht gespeichert.',
        'Ancora niente da mantenere: il gioco non ha salvato dopo il salto.',
        'まだ残すものがありません。ジャンプ後にゲームがセーブしていません。'),
    'Could not write the request.': L(
        'No se pudo escribir la solicitud.', 'Não foi possível gravar o pedido.', 'Impossible d’écrire la demande.',
        'Die Anforderung konnte nicht geschrieben werden.', 'Impossibile scrivere la richiesta.',
        '要求を書き込めませんでした。'),
    'an unknown checkpoint': L('un punto de control desconocido', 'um checkpoint desconhecido',
                               'un point de contrôle inconnu', 'ein unbekannter Checkpoint',
                               'un checkpoint sconosciuto', '不明なチェックポイント'),
    'no save yet': L('aún no hay partida', 'ainda não há jogo salvo', 'pas encore de sauvegarde', 'noch kein Spielstand',
                     'nessun salvataggio ancora', 'セーブデータなし'),
    'Checkpoint {}': L('Punto de control {}', 'Checkpoint {}', 'Point de contrôle {}', 'Checkpoint {}',
                       'Checkpoint {}', 'チェックポイント {}'),
    'Cutscene': L('Cinemática', 'Cena', 'Cinématique', 'Zwischensequenz', 'Filmato', 'カットシーン'),
    'Chapter {}': L('Capítulo {}', 'Capítulo {}', 'Chapitre {}', 'Kapitel {}', 'Capitolo {}', '第{}章'),

    # ---- Text entry, trophy notice ---------------------------------------------------------------------------------
    'Keyboard: type, Backspace to erase, Enter = OK, Esc = cancel': L(
        'Teclado: escribe, Retroceso para borrar, Enter = aceptar, Esc = cancelar',
        'Teclado: digite, Backspace para apagar, Enter = OK, Esc = cancelar',
        'Clavier : tapez, Retour arrière pour effacer, Entrée = OK, Échap = annuler',
        'Tastatur: tippen, Rücktaste zum Löschen, Enter = OK, Esc = abbrechen',
        'Tastiera: digita, Backspace per cancellare, Invio = OK, Esc = annulla',
        'キーボード: 入力、Backspace で削除、Enter = OK、Esc = キャンセル'),
    'Controller: Cross (A) = OK, Circle (B) = cancel': L(
        'Mando: Cruz (A) = aceptar, Círculo (B) = cancelar', 'Controle: Xis (A) = OK, Círculo (B) = cancelar',
        'Manette : Croix (A) = OK, Rond (B) = annuler', 'Controller: Kreuz (A) = OK, Kreis (B) = abbrechen',
        'Controller: Croce (A) = OK, Cerchio (B) = annulla', 'コントローラー: ×ボタン (A) = OK、○ボタン (B) = キャンセル'),
    'Not saved': L('No guardado', 'Não salvo', 'Non sauvegardé', 'Nicht gespeichert', 'Non salvato', 'セーブされていません'),
    'The game could not write its save. The save from before is kept.': L(
        'El juego no pudo escribir su partida guardada. Se conserva la anterior.',
        'O jogo não conseguiu gravar o salvamento. O anterior foi mantido.',
        'Le jeu n’a pas pu écrire sa sauvegarde. La précédente est conservée.',
        'Das Spiel konnte seinen Spielstand nicht schreiben. Der vorherige bleibt erhalten.',
        'Il gioco non ha potuto scrivere il salvataggio. Quello precedente è conservato.',
        'セーブデータを書き込めませんでした。前のセーブデータはそのまま残っています。'),
    'Platinum trophy earned': L('Trofeo de platino obtenido', 'Troféu de platina conquistado',
                                'Trophée de platine obtenu', 'Platin-Trophäe erhalten', 'Trofeo di platino ottenuto',
                                'プラチナトロフィーを獲得しました'),
    'Gold trophy earned': L('Trofeo de oro obtenido', 'Troféu de ouro conquistado', 'Trophée d’or obtenu',
                            'Gold-Trophäe erhalten', "Trofeo d'oro ottenuto", 'ゴールドトロフィーを獲得しました'),
    'Silver trophy earned': L('Trofeo de plata obtenido', 'Troféu de prata conquistado', 'Trophée d’argent obtenu',
                              'Silber-Trophäe erhalten', "Trofeo d'argento ottenuto", 'シルバートロフィーを獲得しました'),
    'Bronze trophy earned': L('Trofeo de bronce obtenido', 'Troféu de bronze conquistado', 'Trophée de bronze obtenu',
                              'Bronze-Trophäe erhalten', 'Trofeo di bronzo ottenuto', 'ブロンズトロフィーを獲得しました'),

    # ---- Shader preparation ----------------------------------------------------------------------------------------
    'Preparing shaders': L('Preparando shaders', 'Preparando shaders', 'Préparation des shaders',
                           'Shader werden vorbereitet', 'Preparazione degli shader', 'シェーダーを準備中'),
    'Preparing pipelines': L('Preparando pipelines', 'Preparando pipelines', 'Préparation des pipelines',
                             'Pipelines werden vorbereitet', 'Preparazione delle pipeline', 'パイプラインを準備中'),
    'Preparing shaders %u / %u%s': L('Preparando shaders %u / %u%s', 'Preparando shaders %u / %u%s',
                                     'Préparation des shaders %u / %u%s', 'Shader werden vorbereitet %u / %u%s',
                                     'Preparazione degli shader %u / %u%s', 'シェーダーを準備中 %u / %u%s'),
    'Preparing pipelines %u / %u%s': L('Preparando pipelines %u / %u%s', 'Preparando pipelines %u / %u%s',
                                       'Préparation des pipelines %u / %u%s', 'Pipelines werden vorbereitet %u / %u%s',
                                       'Preparazione delle pipeline %u / %u%s', 'パイプラインを準備中 %u / %u%s'),
    'Your graphics driver is compiling the shaders again (after a driver update or when its cache was cleared). The '
    'game continues when this is done.': L(
        'El driver gráfico está compilando los shaders de nuevo (tras actualizarlo o borrar su caché). El juego '
        'continúa al terminar.',
        'O driver gráfico está compilando os shaders de novo (após uma atualização ou com o cache dele apagado). O '
        'jogo continua quando terminar.',
        'Le pilote graphique compile à nouveau les shaders (après une mise à jour ou un cache vidé). Le jeu reprend '
        'une fois terminé.',
        'Der Grafiktreiber kompiliert die Shader erneut (nach einem Treiberupdate oder geleertem Cache). Das Spiel geht '
        'danach weiter.',
        'Il driver grafico sta compilando di nuovo gli shader (dopo un aggiornamento o con la sua cache svuotata). Il '
        'gioco riprende al termine.',
        'グラフィックドライバーがシェーダーを再びコンパイルしています（ドライバーの更新後やキャッシュの削除後）。完了するとゲームが続きます。'),
    'This happens once, before your first launch. Later launches start straight away.': L(
        'Esto ocurre una vez, antes del primer inicio. Los siguientes inicios empiezan al momento.',
        'Isso acontece uma vez, antes da primeira inicialização. As próximas começam na hora.',
        'Cela se fait une fois, avant le premier lancement. Les lancements suivants démarrent immédiatement.',
        'Das passiert einmal, vor dem ersten Start. Spätere Starts beginnen sofort.',
        'Succede una volta, prima del primo avvio. Gli avvii successivi partono subito.',
        'これは初回起動前に一度だけ行われます。次回以降はすぐに始まります。'),
    'Step 1 of 2: finding the shaders in your game files (only this once)': L(
        'Paso 1 de 2: buscando los shaders en los archivos del juego (solo esta vez)',
        'Etapa 1 de 2: procurando os shaders nos arquivos do jogo (só desta vez)',
        'Étape 1 sur 2 : recherche des shaders dans les fichiers du jeu (cette fois seulement)',
        'Schritt 1 von 2: Shader in deinen Spieldateien suchen (nur dieses eine Mal)',
        'Passo 1 di 2: ricerca degli shader nei file del gioco (solo questa volta)',
        '手順 1/2: ゲームファイルからシェーダーを検索中(初回のみ)'),
    'Step 1 of 2: loading shaders': L(
        'Paso 1 de 2: cargando los shaders', 'Etapa 1 de 2: carregando os shaders',
        'Étape 1 sur 2 : chargement des shaders', 'Schritt 1 von 2: Shader werden geladen',
        'Passo 1 di 2: caricamento degli shader', '手順 1/2: シェーダーを読み込み中'),
    'Step 1 of 2: building shaders from your game files': L(
        'Paso 1 de 2: creando los shaders a partir de los archivos del juego',
        'Etapa 1 de 2: criando os shaders a partir dos arquivos do jogo',
        'Étape 1 sur 2 : création des shaders à partir des fichiers du jeu',
        'Schritt 1 von 2: Shader aus deinen Spieldateien erstellen',
        'Passo 1 di 2: creazione degli shader dai file del gioco',
        '手順 1/2: ゲームファイルからシェーダーを作成中'),
    'Step 2 of 2: compiling them for your graphics card': L(
        'Paso 2 de 2: compilándolos para tu tarjeta gráfica', 'Etapa 2 de 2: compilando-os para sua placa de vídeo',
        'Étape 2 sur 2 : compilation pour votre carte graphique', 'Schritt 2 von 2: Kompilieren für deine Grafikkarte',
        'Passo 2 di 2: compilazione per la tua scheda video', '手順 2/2: グラフィックカード向けにコンパイル中'),
    'Finishing...': L('Finalizando...', 'Finalizando...', 'Finalisation...', 'Wird abgeschlossen...',
                      'Completamento...', '完了処理中...'),
    # "of 3": a full preparation in play also saves under the page (step 3).
    'Step 1 of 3: finding the shaders in your game files (only this once)': L('Paso 1 de 3: buscando los shaders en los archivos del juego (solo esta vez)', 'Etapa 1 de 3: procurando os shaders nos arquivos do jogo (só desta vez)', 'Étape 1 sur 3 : recherche des shaders dans les fichiers du jeu (cette fois seulement)', 'Schritt 1 von 3: Shader in deinen Spieldateien suchen (nur dieses eine Mal)', 'Passo 1 di 3: ricerca degli shader nei file del gioco (solo questa volta)', '手順 1/3: ゲームファイルからシェーダーを検索中(初回のみ)'),
    # The first start after the update to the one-file shader cache: an earlier build's cache files move into it.
    'Moving the shader cache into one file (only this once)': L(
        'Moviendo la caché de shaders a un solo archivo (solo esta vez)',
        'Movendo o cache de shaders para um único arquivo (só desta vez)',
        'Déplacement du cache de shaders dans un seul fichier (cette fois seulement)',
        'Shader-Cache wird in eine einzige Datei verschoben (nur dieses eine Mal)',
        'Spostamento della cache degli shader in un unico file (solo questa volta)',
        'シェーダーキャッシュを1つのファイルに移動中(初回のみ)'),
    '{} / {} files': L(
        '{} / {} archivos', '{} / {} arquivos', '{} / {} fichiers', '{} / {} Dateien', '{} / {} file',
        '{} / {} ファイル'),
    'Moving the shader cache into one file (only this once) %u / %u files%s': L(
        'Moviendo la caché de shaders a un solo archivo (solo esta vez) %u / %u archivos%s',
        'Movendo o cache de shaders para um único arquivo (só desta vez) %u / %u arquivos%s',
        'Déplacement du cache de shaders dans un seul fichier (cette fois seulement) %u / %u fichiers%s',
        'Shader-Cache wird in eine einzige Datei verschoben (nur dieses eine Mal) %u / %u Dateien%s',
        'Spostamento della cache degli shader in un unico file (solo questa volta) %u / %u file%s',
        'シェーダーキャッシュを1つのファイルに移動中(初回のみ) %u / %u ファイル%s'),
    'Step 1 of 3: loading shaders': L('Paso 1 de 3: cargando los shaders', 'Etapa 1 de 3: carregando os shaders', 'Étape 1 sur 3 : chargement des shaders', 'Schritt 1 von 3: Shader werden geladen', 'Passo 1 di 3: caricamento degli shader', '手順 1/3: シェーダーを読み込み中'),
    'Step 1 of 3: building shaders from your game files': L('Paso 1 de 3: creando los shaders a partir de los archivos del juego', 'Etapa 1 de 3: criando os shaders a partir dos arquivos do jogo', 'Étape 1 sur 3 : création des shaders à partir des fichiers du jeu', 'Schritt 1 von 3: Shader aus deinen Spieldateien erstellen', 'Passo 1 di 3: creazione degli shader dai file del gioco', '手順 1/3: ゲームファイルからシェーダーを作成中'),
    'Step 2 of 3: compiling them for your graphics card': L('Paso 2 de 3: compilándolos para tu tarjeta gráfica', 'Etapa 2 de 3: compilando-os para sua placa de vídeo', 'Étape 2 sur 3 : compilation pour votre carte graphique', 'Schritt 2 von 3: Kompilieren für deine Grafikkarte', 'Passo 2 di 3: compilazione per la tua scheda video', '手順 2/3: グラフィックカード向けにコンパイル中'),
    'Step 3 of 3: saving the prepared shaders': L('Paso 3 de 3: guardando los shaders preparados', 'Etapa 3 de 3: salvando os shaders preparados', 'Étape 3 sur 3 : enregistrement des shaders préparés', 'Schritt 3 von 3: Vorbereitete Shader werden gespeichert', 'Passo 3 di 3: salvataggio degli shader preparati', '手順 3/3: 準備したシェーダーを保存中'),
    'Starting...': L('Iniciando...', 'Iniciando...', 'Démarrage...', 'Wird gestartet...', 'Avvio...', '開始中...'),
    # The next two are one sentence over two centred lines.
    'If a large shader cache causes problems: in the launcher, clear the shader cache and turn off': L(
        'Si una caché de shaders grande da problemas: en el launcher, borra la caché de shaders y desactiva',
        'Se um cache de shaders grande causar problemas: no launcher, limpe o cache de shaders e desligue',
        'Si un gros cache des shaders pose problème : dans le launcher, videz le cache des shaders et désactivez',
        'Wenn ein großer Shader-Cache Probleme macht: Leere im Launcher den Shader-Cache und schalte',
        'Se una cache degli shader grande causa problemi: nel launcher svuota la cache degli shader e disattiva',
        '大きなシェーダーキャッシュで問題が起きる場合: ランチャーでシェーダーキャッシュを消去し、次をオフにしてください:'),
    'Advanced > Shader preparation.': L(
        'Avanzado > Preparación de shaders.', 'Avançado > Preparação de shaders.', 'Avancé > Préparation des shaders.',
        'Erweitert > Shader-Vorbereitung aus.', 'Avanzate > Preparazione degli shader.', '詳細設定 > シェーダーの準備。'),
    'Finding the shaders in your game files (only this once) %.1f / %.1f GB%s': L(
        'Buscando los shaders en los archivos del juego (solo esta vez) %.1f / %.1f GB%s',
        'Procurando os shaders nos arquivos do jogo (só desta vez) %.1f / %.1f GB%s',
        'Recherche des shaders dans les fichiers du jeu (cette fois seulement) %.1f / %.1f Go%s',
        'Shader in deinen Spieldateien suchen (nur dieses eine Mal) %.1f / %.1f GB%s',
        'Ricerca degli shader nei file del gioco (solo questa volta) %.1f / %.1f GB%s',
        'ゲームファイルからシェーダーを検索中(初回のみ) %.1f / %.1f GB%s'),
    # Time left (also sent to the launcher's bar, which shows it as it comes).
    'about {:.0f} min left': L('quedan unos {:.0f} min', 'faltam cerca de {:.0f} min', 'environ {:.0f} min restantes',
                               'noch etwa {:.0f} min', 'circa {:.0f} min rimanenti', '残り約 {:.0f} 分'),
    'about {:.0f} s left': L('quedan unos {:.0f} s', 'faltam cerca de {:.0f} s', 'environ {:.0f} s restantes',
                             'noch etwa {:.0f} s', 'circa {:.0f} s rimanenti', '残り約 {:.0f} 秒'),
    'about {} min {} s left': L('quedan unos {} min {} s', 'faltam cerca de {} min {} s',
                                'environ {} min {} s restantes', 'noch etwa {} min {} s', 'circa {} min {} s rimanenti',
                                '残り約 {} 分 {} 秒'),
    'about {} s left': L('quedan unos {} s', 'faltam cerca de {} s', 'environ {} s restantes', 'noch etwa {} s',
                         'circa {} s rimanenti', '残り約 {} 秒'),
    'Uncharted: saving the prepared shaders, {} left': L(
        'Uncharted: guardando los shaders preparados, quedan {}', 'Uncharted: salvando os shaders preparados, faltam {}',
        'Uncharted : enregistrement des shaders préparés, encore {}', 'Uncharted: vorbereitete Shader werden gespeichert, noch {}',
        'Uncharted: salvataggio degli shader preparati, ne mancano {}', 'Uncharted: 準備したシェーダーを保存中、残り {}'),
    'a few seconds left': L('quedan unos segundos', 'faltam alguns segundos', 'encore quelques secondes',
                            'noch wenige Sekunden', 'mancano pochi secondi', '残り数秒'),
    # ---- The game's save list (sceSaveDataDialog, the overlay's list) ------------------------------------------
    'Load game': L('Cargar partida', 'Carregar jogo', 'Charger une partie', 'Spiel laden', 'Carica partita',
                   'ゲームをロード'),
    'Save game': L('Guardar partida', 'Salvar jogo', 'Sauvegarder la partie', 'Spiel speichern', 'Salva partita',
                   'ゲームをセーブ'),
    'New save': L('Nueva partida guardada', 'Novo jogo salvo', 'Nouvelle sauvegarde', 'Neuer Spielstand',
                  'Nuovo salvataggio', '新規セーブ'),
    # ---- Saves page (your games and the Undo copy) ----------------------------------------------------------------
    'Saves': L('Partidas', 'Jogos salvos', 'Sauvegardes', 'Spielstände', 'Salvataggi', 'セーブ'),
    'Your games': L('Tus partidas', 'Seus jogos', 'Vos parties', 'Deine Spiele', 'Le tue partite', 'あなたのゲーム'),
    'No games yet: they appear once the game has saved.': L(
        'Aún no hay partidas: aparecen cuando el juego guarda.',
        'Ainda não há jogos: eles aparecem quando o jogo salva.',
        'Pas encore de partie : elles apparaissent dès que le jeu sauvegarde.',
        'Noch keine Spiele: Sie erscheinen, sobald das Spiel speichert.',
        'Ancora nessuna partita: compaiono quando il gioco salva.',
        'まだゲームがありません。ゲームがセーブすると表示されます。'),
    'Practice mode: load or delete your games once the game has restarted.': L(
        'Modo práctica: carga o borra tus partidas cuando el juego se haya reiniciado.',
        'Modo de treino: carregue ou apague seus jogos depois que o jogo reiniciar.',
        'Mode entraînement : chargez ou supprimez vos parties une fois le jeu redémarré.',
        'Übungsmodus: Lade oder lösche deine Spiele, sobald das Spiel neu gestartet ist.',
        'Modalità pratica: carica o elimina le tue partite dopo il riavvio del gioco.',
        '練習モード: ゲームの再起動後に、ゲームのロードや削除ができます。'),
    'Load game {}? The game restarts and Continue starts there.': L(
        '¿Cargar la partida {}? El juego se reinicia y Continuar empieza ahí.',
        'Carregar o jogo {}? O jogo reinicia e Continuar começa ali.',
        'Charger la partie {} ? Le jeu redémarre et Continuer reprend là.',
        'Spiel {} laden? Das Spiel startet neu und Fortsetzen beginnt dort.',
        'Caricare la partita {}? Il gioco si riavvia e Continua parte da lì.',
        'ゲーム {} をロードしますか？ゲームが再起動し、コンティニューはそこから始まります。'),
    'Delete game {}? It moves to the savedata-deleted folder (not erased).': L(
        '¿Borrar la partida {}? Pasa a la carpeta savedata-deleted (no se elimina).',
        'Apagar o jogo {}? Ele vai para a pasta savedata-deleted (não é apagado de vez).',
        'Supprimer la partie {} ? Elle est déplacée dans le dossier savedata-deleted (pas effacée).',
        'Spiel {} löschen? Es kommt in den Ordner savedata-deleted (nicht endgültig gelöscht).',
        'Eliminare la partita {}? Viene spostata nella cartella savedata-deleted (non cancellata).',
        'ゲーム {} を削除しますか？savedata-deleted フォルダーに移動します(完全には消えません)。'),
    'Put game {} back as it was before it was saved over? The game restarts and Continue starts there. The save it '
    'replaces becomes the next Undo.': L(
        '¿Devolver la partida {} a como estaba antes de guardar encima? El juego se reinicia y Continuar empieza ahí. '
        'La partida que reemplaza pasa a ser el siguiente Deshacer.',
        'Voltar o jogo {} para como estava antes de salvar por cima? O jogo reinicia e Continuar começa ali. O jogo '
        'salvo que ele substitui vira o próximo Desfazer.',
        'Remettre la partie {} telle qu’elle était avant d’être écrasée ? Le jeu redémarre et Continuer reprend là. '
        'La sauvegarde qu’elle remplace devient le prochain Annuler.',
        'Spiel {} so zurückholen, wie es vor dem Überspeichern war? Das Spiel startet neu und Fortsetzen beginnt '
        'dort. Der ersetzte Spielstand wird das nächste Rückgängig.',
        'Riportare la partita {} com’era prima di salvarci sopra? Il gioco si riavvia e Continua parte da lì. Il '
        'salvataggio che sostituisce diventa il prossimo Annulla.',
        'ゲーム {} を上書きされる前の状態に戻しますか？ゲームが再起動し、コンティニューはそこから始まります。'
        '置き換えられるセーブは次の「元に戻す」になります。'),
    'Delete the Undo copy? It moves to the deleted folder (not erased).': L(
        '¿Borrar la copia de Deshacer? Pasa a la carpeta deleted (no se elimina).',
        'Apagar a cópia de Desfazer? Ela vai para a pasta deleted (não é apagada de vez).',
        'Supprimer la copie Annuler ? Elle est déplacée dans le dossier deleted (pas effacée).',
        'Die Rückgängig-Kopie löschen? Sie kommt in den Ordner deleted (nicht endgültig gelöscht).',
        'Eliminare la copia di Annulla? Viene spostata nella cartella deleted (non cancellata).',
        '「元に戻す」のコピーを削除しますか？deleted フォルダーに移動します(完全には消えません)。'),
    "Your games, as in the game's own Save and Load lists. Treasures, unlocks and trophies are not changed.": L(
        'Tus partidas, como en las listas de guardar y cargar del propio juego. Los tesoros, desbloqueos y trofeos no '
        'cambian.',
        'Seus jogos, como nas listas de salvar e carregar do próprio jogo. Tesouros, desbloqueios e troféus não mudam.',
        'Vos parties, comme dans les listes Sauvegarder et Charger du jeu. Les trésors, déblocages et trophées ne '
        'changent pas.',
        'Deine Spiele, wie in den Speichern- und Laden-Listen des Spiels. Schätze, Freischaltungen und Trophäen '
        'ändern sich nicht.',
        'Le tue partite, come negli elenchi Salva e Carica del gioco. Tesori, sblocchi e trofei non cambiano.',
        'ゲーム本来のセーブ・ロード一覧と同じ、あなたのゲームです。お宝、アンロック、トロフィーは変わりません。'),
    'That game is not there any more.': L(
        'Esa partida ya no está.', 'Esse jogo não está mais lá.', 'Cette partie n’existe plus.',
        'Dieses Spiel gibt es nicht mehr.', 'Quella partita non c’è più.', 'そのゲームはもうありません。'),
    'The game you are playing is not deleted.': L(
        'La partida que estás jugando no se borra.', 'O jogo que você está jogando não é apagado.',
        'La partie en cours n’est pas supprimée.', 'Das Spiel, das du gerade spielst, wird nicht gelöscht.',
        'La partita che stai giocando non viene eliminata.', 'プレイ中のゲームは削除されません。'),
    'Could not delete it.': L('No se pudo borrar.', 'Não foi possível apagar.', 'Suppression impossible.',
                              'Konnte nicht gelöscht werden.', 'Impossibile eliminarla.', '削除できませんでした。'),
    'Game {} deleted (moved to savedata-deleted).': L(
        'Partida {} borrada (movida a savedata-deleted).', 'Jogo {} apagado (movido para savedata-deleted).',
        'Partie {} supprimée (déplacée dans savedata-deleted).', 'Spiel {} gelöscht (nach savedata-deleted verschoben).',
        'Partita {} eliminata (spostata in savedata-deleted).', 'ゲーム {} を削除しました(savedata-deleted に移動)。'),
    'There is nothing to undo.': L('No hay nada que deshacer.', 'Não há nada para desfazer.',
                                   'Il n’y a rien à annuler.', 'Es gibt nichts rückgängig zu machen.',
                                   'Non c’è niente da annullare.', '元に戻すものはありません。'),
    'The Undo copy is deleted (moved to the deleted folder).': L(
        'La copia de Deshacer está borrada (movida a la carpeta deleted).',
        'A cópia de Desfazer foi apagada (movida para a pasta deleted).',
        'La copie Annuler est supprimée (déplacée dans le dossier deleted).',
        'Die Rückgängig-Kopie ist gelöscht (in den Ordner deleted verschoben).',
        'La copia di Annulla è stata eliminata (spostata nella cartella deleted).',
        '「元に戻す」のコピーを削除しました(deleted フォルダーに移動)。'),
    'Where to save': L('Dónde guardar', 'Onde salvar', 'Où sauvegarder', 'Wo speichern', 'Dove salvare',
                       'セーブ先'),
    'Save over this game?': L('¿Guardar encima de esta partida?', 'Salvar por cima deste jogo?',
                              'Écraser cette partie ?', 'Dieses Spiel überspeichern?', 'Salvare sopra questa partita?',
                              'このゲームに上書きしますか？'),
    'Yes, save over it': L('Sí, guardar encima', 'Sim, salvar por cima', 'Oui, l’écraser', 'Ja, überspeichern',
                           'Sì, salva sopra', 'はい、上書きする'),
    'No': L('No', 'Não', 'Non', 'Nein', 'No', 'いいえ'),
    'Game {}': L('Partida {}', 'Jogo {}', 'Partie {}', 'Spiel {}', 'Partita {}', 'ゲーム {}'),
    'Game {} - the one you are playing': L(
        'Partida {} - la que estás jugando', 'Jogo {} - o que você está jogando', 'Partie {} - celle en cours',
        'Spiel {} - das du gerade spielst', 'Partita {} - quella che stai giocando', 'ゲーム {} - プレイ中のゲーム'),
    'No picture': L('Sin imagen', 'Sem imagem', 'Pas d’image', 'Kein Bild', 'Nessuna immagine', '画像なし'),
    'Undo - Game {} as it was before it was saved over': L(
        'Deshacer - la partida {} como estaba antes de guardar encima',
        'Desfazer - o jogo {} como estava antes de salvar por cima',
        'Annuler - la partie {} telle qu’elle était avant d’être écrasée',
        'Rückgängig - Spiel {}, wie es vor dem Überspeichern war',
        'Annulla - la partita {} com’era prima di salvarci sopra',
        '元に戻す - 上書きされる前のゲーム {}'),
    'Kept {}': L('Conservada {}', 'Guardado {}', 'Conservée {}', 'Aufbewahrt {}', 'Conservata {}', '保存日時 {}'),
    "There is no room for another game: delete one in the game's save list first.": L(
        'No hay sitio para otra partida: primero borra una en la lista de partidas del juego.',
        'Não há espaço para outro jogo: apague um na lista de jogos salvos do jogo primeiro.',
        'Il n’y a pas de place pour une autre partie : supprimez-en d’abord une dans la liste des sauvegardes du jeu.',
        'Kein Platz für ein weiteres Spiel: Lösche zuerst eines in der Spielstandliste des Spiels.',
        'Non c’è spazio per un’altra partita: eliminane prima una nell’elenco dei salvataggi del gioco.',
        'これ以上ゲームを追加できません。先にゲームのセーブ一覧でひとつ削除してください。'),
    'OK': L('Aceptar', 'OK', 'OK', 'OK', 'OK', 'OK'),
    'Delete': L('Borrar', 'Apagar', 'Supprimer', 'Löschen', 'Elimina', '削除'),
    'Delete: press again': L('Borrar: pulsa otra vez', 'Apagar: pressione de novo', 'Supprimer : appuie encore',
                             'Löschen: noch einmal drücken', 'Elimina: premi di nuovo', '削除: もう一度押してください'),
    'Up/Down or D-pad: choose   Enter or Cross (A): OK   Esc or Circle (B): cancel': L(
        'Arriba/Abajo o cruceta: elegir   Enter o Cruz (A): aceptar   Esc o Círculo (B): cancelar',
        'Cima/Baixo ou direcional: escolher   Enter ou X (A): OK   Esc ou Círculo (B): cancelar',
        'Haut/Bas ou croix directionnelle : choisir   Entrée ou Croix (A) : OK   Échap ou Rond (B) : annuler',
        'Auf/Ab oder Steuerkreuz: wählen   Enter oder Kreuz (A): OK   Esc oder Kreis (B): abbrechen',
        'Su/Giù o croce direzionale: scegli   Invio o Croce (A): OK   Esc o Cerchio (B): annulla',
        '上下キーまたは方向キー: 選択   Enter または × (A): OK   Esc または ○ (B): キャンセル'),
    'Mouse: point to choose, click = OK, right button = cancel': L(
        'Ratón: señala para elegir, clic = aceptar, botón derecho = cancelar',
        'Mouse: aponte para escolher, clique = OK, botão direito = cancelar',
        'Souris : pointe pour choisir, clic = OK, bouton droit = annuler',
        'Maus: zeigen zum Wählen, Klick = OK, rechte Taste = abbrechen',
        'Mouse: punta per scegliere, clic = OK, tasto destro = annulla',
        'マウス: ポイントで選択、クリック = OK、右ボタン = キャンセル'),
    'Press Delete or Triangle (Y) AGAIN to delete this save (it goes to savedata-deleted)': L(
        'Pulsa Supr o Triángulo (Y) OTRA VEZ para borrar esta partida (va a savedata-deleted)',
        'Pressione Delete ou Triângulo (Y) DE NOVO para apagar este jogo salvo (vai para savedata-deleted)',
        'Appuie ENCORE sur Suppr ou Triangle (Y) pour supprimer cette sauvegarde (elle va dans savedata-deleted)',
        'Entf oder Dreieck (Y) NOCH EINMAL drücken, um diesen Spielstand zu löschen (er kommt nach savedata-deleted)',
        'Premi DI NUOVO Canc o Triangolo (Y) per eliminare questo salvataggio (va in savedata-deleted)',
        'もう一度 Delete または △ (Y) を押すとこのセーブを削除します（savedata-deleted に移動）'),
    'Delete or Triangle (Y): delete this save': L(
        'Supr o Triángulo (Y): borrar esta partida', 'Delete ou Triângulo (Y): apagar este jogo salvo',
        'Suppr ou Triangle (Y) : supprimer cette sauvegarde', 'Entf oder Dreieck (Y): diesen Spielstand löschen',
        'Canc o Triangolo (Y): elimina questo salvataggio', 'Delete または △ (Y): このセーブを削除'),
    'Select a save, then Delete or Triangle (Y) to delete it': L(
        'Elige una partida y luego Supr o Triángulo (Y) para borrarla',
        'Escolha um jogo salvo e depois Delete ou Triângulo (Y) para apagá-lo',
        'Choisis une sauvegarde, puis Suppr ou Triangle (Y) pour la supprimer',
        'Spielstand wählen, dann Entf oder Dreieck (Y) zum Löschen',
        'Scegli un salvataggio, poi Canc o Triangolo (Y) per eliminarlo',
        'セーブを選んで Delete または △ (Y) で削除'),
    'Your game': L('Tu partida', 'Seu jogo', 'Ta partie', 'Dein Spiel', 'La tua partita', 'あなたのゲーム'),
    'Current save - where Continue starts': L(
        'Partida actual - donde empieza Continuar', 'Jogo atual - onde Continuar começa',
        'Sauvegarde actuelle - là où Continuer reprend', 'Aktueller Spielstand - hier setzt Fortsetzen an',
        'Salvataggio attuale - da qui riparte Continua', '現在のセーブ - 「つづきから」の開始地点'),
    'Your save slots (made with Save here: Insert > Save slots)': L(
        'Tus ranuras (creadas con Guardar aquí: Insert > Ranuras de guardado)',
        'Seus slots (criados com Salvar aqui: Insert > Slots de salvamento)',
        'Tes emplacements (créés avec Sauvegarder ici : Insert > Emplacements de sauvegarde)',
        'Deine Speicherplätze (mit Hier speichern angelegt: Insert > Speicherplätze)',
        'I tuoi slot (creati con Salva qui: Insert > Slot di salvataggio)',
        'あなたのセーブスロット（ここにセーブで作成: Insert > セーブスロット）'),
    'Undo': L('Deshacer', 'Desfazer', 'Annuler', 'Rückgängig', 'Annulla', '元に戻す'),
    'Slot {}': L('Ranura {}', 'Slot {}', 'Emplacement {}', 'Speicherplatz {}', 'Slot {}', 'スロット {}'),
    'Saved {}': L('Guardada {}', 'Salvo {}', 'Sauvegardée {}', 'Gespeichert {}', 'Salvato {}', 'セーブ日時 {}'),
    'Undo last load - back to your save from before it': L(
        'Deshacer la última carga - vuelve a tu partida de antes',
        'Desfazer o último carregamento - volta ao seu jogo salvo de antes',
        'Annuler le dernier chargement - retour à ta sauvegarde d’avant',
        'Letztes Laden rückgängig - zurück zu deinem Spielstand von davor',
        "Annulla l'ultimo caricamento - torna al salvataggio di prima",
        '最後のロードを取り消す - その前のセーブに戻る'),
    'Undo the load of {} - back to your save from before it': L(
        'Deshacer la carga del {} - vuelve a tu partida de antes',
        'Desfazer o carregamento de {} - volta ao seu jogo salvo de antes',
        'Annuler le chargement du {} - retour à ta sauvegarde d’avant',
        'Laden vom {} rückgängig - zurück zu deinem Spielstand von davor',
        "Annulla il caricamento del {} - torna al salvataggio di prima",
        '{} のロードを取り消す - その前のセーブに戻る'),
    # ---- Mouse look ------------------------------------------------------------------------------------------------
    'Camera up and down': L('Cámara arriba y abajo', 'Câmera para cima e para baixo', 'Caméra haut et bas',
                            'Kamera hoch und runter', 'Telecamera su e giù', 'カメラの上下'),
    "Aiming: times the mouse sensitivity while aiming (1.00 the same as looking around). Vertical: times it for up "
    "and down. Camera up and down: the normal camera's up and down only (it moves along the game's arc, slower than "
    "sideways). Ctrl+click to type a value.": L(
        'Apuntar: multiplica la sensibilidad del ratón al apuntar (1.00 igual que al mirar). Vertical: la multiplica '
        'arriba y abajo. Cámara arriba y abajo: solo el arriba y abajo de la cámara normal (sigue el arco del juego, '
        'más lento que hacia los lados). Ctrl+clic para escribir un valor.',
        'Mirar: multiplica a sensibilidade do mouse ao mirar (1.00 igual a olhar em volta). Vertical: multiplica para '
        'cima e para baixo. Câmera para cima e para baixo: só o cima e baixo da câmera normal (segue o arco do jogo, '
        'mais lento que para os lados). Ctrl+clique para digitar um valor.',
        'Visée : multiplie la sensibilité de la souris en visant (1.00 comme pour regarder). Vertical : la multiplie '
        'pour le haut et le bas. Caméra haut et bas : seulement le haut et le bas de la caméra normale (elle suit '
        "l'arc du jeu, plus lente que sur les côtés). Ctrl+clic pour saisir une valeur.",
        'Zielen: Faktor der Mausempfindlichkeit beim Zielen (1.00 wie beim Umsehen). Vertikal: Faktor für hoch und '
        'runter. Kamera hoch und runter: nur hoch und runter der normalen Kamera (sie folgt dem Bogen des Spiels, '
        'langsamer als seitwärts). Strg+Klick, um einen Wert einzugeben.',
        "Mira: moltiplica la sensibilità del mouse mentre miri (1.00 come quando ti guardi intorno). Verticale: la "
        "moltiplica per su e giù. Telecamera su e giù: solo su e giù della telecamera normale (segue l'arco del "
        "gioco, più lenta che di lato). Ctrl+clic per digitare un valore.",
        'エイム: エイム中のマウス感度の倍率（1.00 で見回しと同じ）。縦: 上下の倍率。カメラの上下: 通常カメラの上下のみ'
        '（ゲームの弧に沿って動き、左右より遅い）。Ctrl+クリックで値を入力。'),
    'Save a copy into a slot as well': L(
        'Guarda también una copia en una ranura', 'Salve também uma cópia em um slot',
        'Sauvegarde aussi une copie dans un emplacement', 'Zusätzlich eine Kopie in einem Speicherplatz sichern',
        'Salva anche una copia in uno slot', 'スロットにもコピーをセーブ'),
    'Slot {} - empty': L('Ranura {} - vacía', 'Slot {} - vazio', 'Emplacement {} - vide', 'Speicherplatz {} - leer',
                         'Slot {} - vuoto', 'スロット {} - 空き'),
    'Your game saves as usual, and a copy goes here': L(
        'Tu partida se guarda como siempre y una copia va aquí', 'Seu jogo salva como sempre e uma cópia vai aqui',
        'Ta partie est sauvegardée comme d’habitude, et une copie va ici',
        'Dein Spiel speichert wie gewohnt, und eine Kopie kommt hierher',
        'La partita si salva come sempre e una copia va qui', 'いつも通りセーブされ、ここにもコピーされます'),
    # ---- HDR section (Settings page, HDR10 output only) --------------------------------------------------------
    'HDR': L('HDR', 'HDR', 'HDR', 'HDR', 'HDR', 'HDR'),
    'Paper white (nits)': L('Blanco de papel (nits)', 'Branco de papel (nits)', 'Blanc papier (nits)',
                            'Papierweiß (Nits)', 'Bianco carta (nits)', 'ペーパーホワイト (nits)'),
    'Peak brightness (nits)': L('Brillo máximo (nits)', 'Brilho máximo (nits)', 'Luminosité maximale (nits)',
                                'Spitzenhelligkeit (Nits)', 'Luminosità massima (nits)', 'ピークの明るさ (nits)'),
    "Paper white: the brightness of white in the game, the HUD and the menus. Peak: your display's peak brightness. "
    "Both start from the launcher's values each time the game starts.": L(
        'Blanco de papel: el brillo del blanco en el juego, el HUD y los menús. Máximo: el brillo máximo de tu '
        'pantalla. Ambos parten de los valores del launcher cada vez que se inicia el juego.',
        'Branco de papel: o brilho do branco no jogo, no HUD e nos menus. Máximo: o brilho máximo da sua tela. Os '
        'dois partem dos valores do launcher toda vez que o jogo inicia.',
        'Blanc papier : la luminosité du blanc dans le jeu, le HUD et les menus. Maximale : la luminosité maximale de '
        'votre écran. Les deux repartent des valeurs du launcher à chaque démarrage du jeu.',
        'Papierweiß: die Helligkeit von Weiß im Spiel, im HUD und in den Menüs. Spitze: die Spitzenhelligkeit deines '
        'Bildschirms. Beide beginnen bei jedem Spielstart mit den Werten des Launchers.',
        "Bianco carta: la luminosità del bianco nel gioco, nell'HUD e nei menu. Massima: la luminosità massima del "
        "tuo schermo. Entrambi ripartono dai valori del launcher a ogni avvio del gioco.",
        'ペーパーホワイト: ゲーム、HUD、メニューのホワイトの明るさです。ピーク: ディスプレイのピークの明るさです。'
        'どちらもゲーム起動時に毎回ランチャーの値から始まります。'),
    "Scene HDR (the game's own highlights)": L(
        'HDR de escena (las luces altas del propio juego)', 'HDR da cena (os realces do próprio jogo)',
        'HDR de la scène (les hautes lumières du jeu)', 'Szenen-HDR (die Spitzlichter des Spiels)',
        'HDR della scena (le alte luci del gioco)', 'シーン HDR (ゲーム本来のハイライト)'),
    'Exposure': L('Exposición', 'Exposição', 'Exposition', 'Belichtung', 'Esposizione', '露出'),
    'Highlights start': L('Inicio de las luces altas', 'Início dos realces', 'Début des hautes lumières',
                          'Beginn der Spitzlichter', 'Inizio delle alte luci', 'ハイライトの開始'),
    'Where HDR brightness begins: higher keeps sunlit surfaces at paper white; only bright highlights go brighter.': L(
        'Dónde empieza el brillo HDR: más alto mantiene las superficies al sol en el blanco de papel; solo las luces '
        'altas intensas brillan más.',
        'Onde começa o brilho HDR: mais alto mantém as superfícies ao sol no branco de papel; só os realces fortes '
        'ficam mais brilhantes.',
        'Là où commence la luminosité HDR : plus haut garde les surfaces au soleil au blanc papier ; seules les hautes '
        'lumières vives deviennent plus lumineuses.',
        'Wo die HDR-Helligkeit beginnt: höher hält sonnenbeschienene Flächen bei Papierweiß; nur helle Spitzlichter '
        'werden heller.',
        "Dove inizia la luminosità HDR: più alto mantiene le superfici al sole al bianco carta; solo le alte luci "
        "intense diventano più luminose.",
        'HDR の明るさが始まるところです。高くするとひなたの面はペーパーホワイトのままで、強いハイライトだけがより'
        '明るくなります。'),
    'Saturation': L('Saturación', 'Saturação', 'Saturation', 'Sättigung', 'Saturazione', 'サチュレーション'),
    'Highlight saturation': L('Saturación de luces altas', 'Saturação dos realces', 'Saturation des hautes lumières',
                              'Sättigung der Spitzlichter', 'Saturazione delle alte luci', 'ハイライトのサチュレーション'),
    'Contrast': L('Contraste', 'Contraste', 'Contraste', 'Kontrast', 'Contrasto', 'コントラスト'),
    'Colour restoration': L('Restauración del color', 'Restauração da cor', 'Restauration des couleurs',
                            'Farbwiederherstellung', 'Ripristino del colore', 'カラーリストア'),
    'Blowout restoration': L('Restauración de zonas quemadas', 'Restauração de áreas estouradas',
                             'Restauration des zones brûlées', 'Wiederherstellung ausgebrannter Lichter',
                             'Ripristino delle zone bruciate', 'ブローアウトリストア'),
    'Hue correction': L('Corrección de tono', 'Correção de matiz', 'Correction de teinte', 'Farbtonkorrektur',
                        'Correzione della tinta', 'ヒューコレクション'),
    'Per-channel tone mapping': L('Mapeo de tonos por canal', 'Mapeamento de tons por canal',
                                  'Mappage des tons par canal', 'Tonemapping pro Kanal', 'Tone mapping per canale',
                                  'チャンネルごとのトーンマッピング'),
    "The tone mapping of the game's scene into HDR (RenoDX). Colour restoration brings back the colour strength of "
    "the game's own grading (per-channel chrominance correction); blowout restoration keeps colour in highlights "
    "that would turn white; hue correction keeps the game's hues. Per-channel tone mapping: each colour channel on "
    "its own, as the game's curve does (richer colours, bright ones shift towards white); off: by brightness.": L(
        'El mapeo de tonos de la escena del juego a HDR (RenoDX). La restauración del color recupera la intensidad '
        'del color de la gradación del propio juego (corrección de crominancia por canal); la restauración de zonas '
        'quemadas mantiene el color en las luces altas que se volverían blancas; la corrección de tono mantiene los '
        'tonos del juego. Mapeo por canal: cada canal de color por separado, como hace la curva del juego (colores más '
        'ricos, los brillantes tienden al blanco); desactivado: por brillo.',
        'O mapeamento de tons da cena do jogo para HDR (RenoDX). A restauração da cor traz de volta a intensidade da '
        'cor da gradação do próprio jogo (correção de crominância por canal); a restauração de áreas estouradas '
        'mantém a cor nos realces que ficariam brancos; a correção de matiz mantém os matizes do jogo. Mapeamento por '
        'canal: cada canal de cor separadamente, como faz a curva do jogo (cores mais ricas, as claras tendem ao '
        'branco); desligado: pelo brilho.',
        'Le mappage des tons de la scène du jeu en HDR (RenoDX). La restauration des couleurs ramène l’intensité des '
        'couleurs de l’étalonnage du jeu (correction de chrominance par canal) ; la restauration des zones brûlées '
        'garde la couleur des hautes lumières qui deviendraient blanches ; la correction de teinte garde les teintes '
        'du jeu. Mappage par canal : chaque canal de couleur à part, comme la courbe du jeu (couleurs plus riches, les '
        'claires tirent vers le blanc) ; désactivé : selon la luminosité.',
        'Das Tonemapping der Spielszene in HDR (RenoDX). Die Farbwiederherstellung holt die Farbstärke der eigenen '
        'Farbgebung des Spiels zurück (Chrominanzkorrektur pro Kanal); die Wiederherstellung ausgebrannter Lichter '
        'erhält die Farbe in Spitzlichtern, die weiß würden; die Farbtonkorrektur erhält die Farbtöne des Spiels. '
        'Tonemapping pro Kanal: jeder Farbkanal für sich, wie die Kurve des Spiels (sattere Farben, helle gehen ins '
        'Weiße); aus: nach Helligkeit.',
        "Il tone mapping della scena del gioco in HDR (RenoDX). Il ripristino del colore riporta l'intensità del "
        "colore della gradazione del gioco (correzione della crominanza per canale); il ripristino delle zone "
        "bruciate mantiene il colore nelle alte luci che diventerebbero bianche; la correzione della tinta mantiene le "
        "tinte del gioco. Tone mapping per canale: ogni canale di colore a sé, come fa la curva del gioco (colori più "
        "ricchi, quelli chiari tendono al bianco); disattivato: in base alla luminosità.",
        'ゲームのシーンを HDR にするトーンマッピング (RenoDX) です。カラーリストア: ゲーム本来のグレーディングの'
        'カラーの強さに近づけます。ブローアウトリストア: ホワイトになるハイライトのカラーを保ちます。'
        'ヒューコレクション: ゲームのヒューを保ちます。チャンネルごとのトーンマッピング: ゲームのカーブと同じく'
        'カラーチャンネルごとに処理します (カラーが強くなり、明るいカラーはホワイトに近づきます)。オフ: 明るさで'
        '処理します。'),
    "The game's picture in HDR (menus, videos, no scene HDR)": L(
        'La imagen del juego en HDR (menús, vídeos, sin HDR de escena)',
        'A imagem do jogo em HDR (menus, vídeos, sem HDR da cena)',
        'L’image du jeu en HDR (menus, vidéos, sans HDR de la scène)',
        'Das Bild des Spiels in HDR (Menüs, Videos, ohne Szenen-HDR)',
        "L'immagine del gioco in HDR (menu, video, senza HDR della scena)",
        'HDR でのゲームの画像 (メニュー、ムービー、シーン HDR なし)'),
    'Gamma': L('Gamma', 'Gama', 'Gamma', 'Gamma', 'Gamma', 'ガンマ'),
    'Picture saturation': L('Saturación de la imagen', 'Saturação da imagem', 'Saturation de l’image',
                            'Bildsättigung', "Saturazione dell'immagine", '画像のサチュレーション'),
    "Gamma: 2.2 is the display the games were made for; 2.4 gives deeper shadows. Saturation: 1.00 is the game's own "
    "colour; above it colours get stronger, using the wider colour range of HDR.": L(
        'Gamma: 2.2 es la pantalla para la que se hicieron los juegos; 2.4 da sombras más profundas. Saturación: 1.00 '
        'es el color del propio juego; por encima, los colores se intensifican usando la gama más amplia del HDR.',
        'Gama: 2.2 é a tela para a qual os jogos foram feitos; 2.4 dá sombras mais profundas. Saturação: 1.00 é a cor '
        'do próprio jogo; acima disso as cores ficam mais fortes, usando a gama mais ampla do HDR.',
        'Gamma : 2.2 est l’écran pour lequel les jeux ont été faits ; 2.4 donne des ombres plus profondes. '
        'Saturation : 1.00 est la couleur du jeu ; au-delà, les couleurs se renforcent avec la gamme plus large du '
        'HDR.',
        'Gamma: 2.2 ist der Bildschirm, für den die Spiele gemacht wurden; 2.4 ergibt tiefere Schatten. Sättigung: '
        '1.00 ist die Farbe des Spiels; darüber werden die Farben kräftiger und nutzen den größeren Farbraum von HDR.',
        "Gamma: 2.2 è lo schermo per cui i giochi sono stati fatti; 2.4 dà ombre più profonde. Saturazione: 1.00 è il "
        "colore del gioco; sopra, i colori diventano più intensi usando la gamma più ampia dell'HDR.",
        'ガンマ: 2.2 はゲームが作られた時のディスプレイです。2.4 ではシャドウのコントラストが上がります。'
        'サチュレーション: 1.00 はゲーム本来のカラーです。これより上ではカラーが強くなり、HDR のワイドな'
        'カラーガマットを使います。'),
    'Gamut expansion': L('Expansión de la gama', 'Expansão da gama', 'Expansion de la gamme', 'Farbraumerweiterung',
                         'Espansione della gamma', 'ガマット エクスパンション'),
    'Spreads colours into the HDR colour range, like wide-gamut monitors show SDR; 0 = accurate colours, 1 = as a P3 '
    'monitor, 2 = the full HDR range. Brightness stays the same.': L(
        'Extiende los colores a la gama de color del HDR, como los monitores de gama amplia muestran el SDR; 0 = colores '
        'exactos, 1 = como un monitor P3, 2 = toda la gama del HDR. El brillo no cambia.',
        'Espalha as cores pela gama de cores do HDR, como os monitores de gama ampla mostram o SDR; 0 = cores exatas, '
        '1 = como um monitor P3, 2 = toda a gama do HDR. O brilho não muda.',
        'Étend les couleurs dans la gamme de couleurs du HDR, comme les écrans à gamme étendue affichent le SDR ; '
        '0 = couleurs exactes, 1 = comme un écran P3, 2 = toute la gamme du HDR. La luminosité ne change pas.',
        'Spreizt die Farben in den Farbraum von HDR, wie Monitore mit großem Farbraum SDR zeigen; 0 = genaue Farben, '
        '1 = wie ein P3-Monitor, 2 = der ganze HDR-Farbraum. Die Helligkeit bleibt gleich.',
        "Allarga i colori nella gamma di colori dell'HDR, come i monitor a gamma ampia mostrano l'SDR; 0 = colori "
        "esatti, 1 = come un monitor P3, 2 = tutta la gamma dell'HDR. La luminosità non cambia.",
        'ワイドガマットのモニターで SDR を表示する時のように、カラーを HDR のカラーガマットへひろげます。'
        '0 = 正確なカラー、1 = P3 モニターと同じ、2 = HDR のカラーガマットいっぱい。明るさは変わりません。'),
    'Reset HDR settings': L('Restablecer ajustes HDR', 'Redefinir configurações HDR', 'Réinitialiser les réglages HDR',
                            'HDR-Einstellungen zurücksetzen', 'Ripristina le impostazioni HDR', 'HDR 設定をリセット'),
    # ---- HDR section: scene tone mapping modes, compare, vivid HUD (0.3.6.57 HDR branch) ------------------------
    'Tone mapping': L('Mapeo de tonos', 'Mapeamento de tons', 'Mappage tonal', 'Tone-Mapping', 'Mappatura dei toni',
                      'トーンマッピング'),
    'RenoDX tone mapping': L('Mapeo de tonos RenoDX', 'Mapeamento de tons RenoDX', 'Mappage tonal RenoDX',
                             'RenoDX-Tone-Mapping', 'Mappatura dei toni RenoDX', 'RenoDX トーンマッピング'),
    'Game curve extended': L('Curva del juego extendida', 'Curva do jogo estendida', 'Courbe du jeu prolongée',
                             'Spielkurve verlängert', 'Curva del gioco estesa', 'ゲームのカーブを延長'),
    'SDR + highlights': L('SDR + luces altas', 'SDR + realces', 'SDR + hautes lumières', 'SDR + Spitzlichter',
                          'SDR + alte luci', 'SDR + ハイライト'),
    'Knee': L('Punto de inflexión', 'Ponto de inflexão', 'Point d’inflexion', 'Knickpunkt', 'Punto di ginocchio',
              'ニー'),
    'Highlight strength': L('Intensidad de las luces altas', 'Intensidade dos realces', 'Intensité des hautes lumières',
                            'Stärke der Spitzlichter', 'Intensità delle alte luci', 'ハイライトの強さ'),
    'SDR|HDR compare': L('Comparar SDR|HDR', 'Comparar SDR|HDR', 'Comparer SDR|HDR', 'SDR|HDR-Vergleich',
                         'Confronto SDR|HDR', 'SDR|HDR 比較'),
    "RenoDX: the earlier mapping (the sliders below). Game curve extended: the game's own filmic curve exactly up to "
    "its turning point, then straight on into HDR (as RenoDX's The Last of Us Part II mod). SDR + highlights: the "
    "game's SDR picture exactly below the knee, the scene's own brightness above it. Compare: the left part of the "
    'screen shows the SDR picture (0 = off).': L(
        'RenoDX: el mapeo anterior (los controles de abajo). Curva del juego extendida: la curva fílmica del juego '
        'exactamente hasta su punto de inflexión y después en línea recta hacia el HDR (como el mod RenoDX de The '
        'Last of Us Part II). SDR + luces altas: la imagen SDR del juego exactamente por debajo del punto de '
        'inflexión y el brillo propio de la escena por encima. Comparar: la parte izquierda de la pantalla muestra '
        'la imagen SDR (0 = desactivado).',
        'RenoDX: o mapeamento anterior (os controles abaixo). Curva do jogo estendida: a curva fílmica do jogo '
        'exatamente até o ponto de inflexão e depois em linha reta para o HDR (como o mod RenoDX de The Last of Us '
        'Part II). SDR + realces: a imagem SDR do jogo exatamente abaixo do ponto de inflexão e o brilho da própria '
        'cena acima dele. Comparar: a parte esquerda da tela mostra a imagem SDR (0 = desligado).',
        'RenoDX : le mappage précédent (les curseurs ci-dessous). Courbe du jeu prolongée : la courbe filmique du '
        'jeu exactement jusqu’à son point d’inflexion, puis en ligne droite vers le HDR (comme le mod RenoDX de The '
        'Last of Us Part II). SDR + hautes lumières : l’image SDR du jeu exactement sous le point d’inflexion, la '
        'luminosité propre de la scène au-dessus. Comparer : la partie gauche de l’écran montre l’image SDR '
        '(0 = désactivé).',
        'RenoDX: das bisherige Mapping (die Regler unten). Spielkurve verlängert: die Filmkurve des Spiels genau bis '
        'zu ihrem Wendepunkt, danach geradlinig weiter ins HDR (wie die RenoDX-Mod für The Last of Us Part II). '
        'SDR + Spitzlichter: das SDR-Bild des Spiels unterhalb des Knickpunkts unverändert, darüber die Helligkeit '
        'der Szene selbst. Vergleich: Der linke Teil des Bildschirms zeigt das SDR-Bild (0 = aus).',
        'RenoDX: la mappatura precedente (i cursori qui sotto). Curva del gioco estesa: la curva filmica del gioco '
        'esattamente fino al suo punto di flesso, poi in linea retta verso l’HDR (come la mod RenoDX di The Last of '
        'Us Part II). SDR + alte luci: l’immagine SDR del gioco esattamente sotto il punto di ginocchio, la '
        'luminosità propria della scena sopra. Confronto: la parte sinistra dello schermo mostra l’immagine SDR '
        '(0 = disattivato).',
        'RenoDX: これまでのマッピング(下のスライダー)。ゲームのカーブを延長: ゲームのフィルミックカーブを変曲点まで'
        'そのまま使い、その先は直線で HDR へ伸ばします(RenoDX の The Last of Us Part II MOD と同じ方法)。'
        'SDR + ハイライト: ニーより下はゲームの SDR 映像そのまま、上はシーン本来の明るさ。比較: 画面の左側に '
        'SDR 映像を表示します(0 = オフ)。'),
    'Vivid HUD': L('HUD vivo', 'HUD vívido', 'HUD éclatant', 'Kräftiges HUD', 'HUD vivido', '鮮やかな HUD'),
    "The HUD in wider colours, as a wide-gamut monitor shows SDR. Off: the HUD's exact colours.": L(
        'El HUD con colores más amplios, como un monitor de gama amplia muestra el SDR. Desactivado: los colores '
        'exactos del HUD.',
        'O HUD com cores mais amplas, como um monitor de gama ampla mostra o SDR. Desligado: as cores exatas do HUD.',
        'Le HUD avec des couleurs plus étendues, comme un écran à large gamut affiche le SDR. Désactivé : les '
        'couleurs exactes du HUD.',
        'Das HUD in kräftigeren Farben, so wie ein Wide-Gamut-Monitor SDR zeigt. Aus: die exakten Farben des HUD.',
        'L’HUD con colori più ampi, come un monitor wide gamut mostra l’SDR. Disattivato: i colori esatti dell’HUD.',
        'ワイドガマットのモニターが SDR を表示する時のように、HUD をより広いカラーで表示します。オフ: HUD の正確な'
        'カラー。'),
    # ---- the menu rework: Menu style, performance display, cheats, restart prompt (texts the launcher does not have) ----
    'LB / L1': L(
        'LB / L1', 'LB / L1', 'LB / L1', 'LB / L1', 'LB / L1', 'LB / L1'),
    'RB / R1': L(
        'RB / R1', 'RB / R1', 'RB / R1', 'RB / R1', 'RB / R1', 'RB / R1'),
    'LT / L2': L(
        'LT / L2', 'LT / L2', 'LT / L2', 'LT / L2', 'LT / L2', 'LT / L2'),
    'RT / R2': L(
        'RT / R2', 'RT / R2', 'RT / R2', 'RT / R2', 'RT / R2', 'RT / R2'),
    'Start / Options': L(
        'Start / Options', 'Start / Options', 'Start / Options', 'Start / Options', 'Start / Options', 'Start / Options'),
    'Back / Share': L(
        'Back / Share', 'Back / Share', 'Back / Share', 'Back / Share', 'Back / Share', 'Back / Share'),
    '3840 × 2160 (4K)': L(
        '3840 × 2160 (4K)', '3840 × 2160 (4K)', '3840 × 2160 (4K)', '3840 × 2160 (4K)', '3840 × 2160 (4K)', '3840 × 2160 (4K)'),
    '3840 × 2160 (16:9, 4K)': L(
        '3840 × 2160 (16:9, 4K)', '3840 × 2160 (16:9, 4K)', '3840 × 2160 (16:9, 4K)', '3840 × 2160 (16:9, 4K)', '3840 × 2160 (16:9, 4K)', '3840 × 2160 (16:9, 4K)'),
    'FIFO Relaxed': L(
        'FIFO Relaxed', 'FIFO Relaxed', 'FIFO Relaxed', 'FIFO Relaxed', 'FIFO Relaxed', 'FIFO Relaxed'),
    '120 FPS': L(
        '120 FPS', '120 FPS', '120 FPS', '120 FPS', '120 FPS', '120 FPS'),
    '30 FPS': L(
        '30 FPS', '30 FPS', '30 FPS', '30 FPS', '30 FPS', '30 FPS'),
    '45 FPS': L(
        '45 FPS', '45 FPS', '45 FPS', '45 FPS', '45 FPS', '45 FPS'),
    '60 FPS': L(
        '60 FPS', '60 FPS', '60 FPS', '60 FPS', '60 FPS', '60 FPS'),
    '90 FPS': L(
        '90 FPS', '90 FPS', '90 FPS', '90 FPS', '90 FPS', '90 FPS'),
    '144 FPS': L(
        '144 FPS', '144 FPS', '144 FPS', '144 FPS', '144 FPS', '144 FPS'),
    'Uncharted': L(
        'Uncharted', 'Uncharted', 'Uncharted', 'Uncharted', 'Uncharted', 'Uncharted'),
    '4x': L(
        '4x', '4x', '4x', '4x', '4x', '4x'),
    '8x': L(
        '8x', '8x', '8x', '8x', '8x', '8x'),
    '16x': L(
        '16x', '16x', '16x', '16x', '16x', '16x'),
    'TAA': L(
        'TAA', 'TAA', 'TAA', 'TAA', 'TAA', 'TAA'),
    'NVIDIA DLSS / DLAA (GeForce RTX)': L(
        'NVIDIA DLSS / DLAA (GeForce RTX)', 'NVIDIA DLSS / DLAA (GeForce RTX)', 'NVIDIA DLSS / DLAA (GeForce RTX)', 'NVIDIA DLSS / DLAA (GeForce RTX)', 'NVIDIA DLSS / DLAA (GeForce RTX)', 'NVIDIA DLSS / DLAA (GeForce RTX)'),
    'K (DLSS 4)': L(
        'K (DLSS 4)', 'K (DLSS 4)', 'K (DLSS 4)', 'K (DLSS 4)', 'K (DLSS 4)', 'K (DLSS 4)'),
    'L (DLSS 4.5)': L(
        'L (DLSS 4.5)', 'L (DLSS 4.5)', 'L (DLSS 4.5)', 'L (DLSS 4.5)', 'L (DLSS 4.5)', 'L (DLSS 4.5)'),
    'M (DLSS 4.5)': L(
        'M (DLSS 4.5)', 'M (DLSS 4.5)', 'M (DLSS 4.5)', 'M (DLSS 4.5)', 'M (DLSS 4.5)', 'M (DLSS 4.5)'),
    'NVIDIA DLSS Frame Generation (GeForce RTX 40/50)': L(
        'NVIDIA DLSS Frame Generation (GeForce RTX 40/50)', 'NVIDIA DLSS Frame Generation (GeForce RTX 40/50)', 'NVIDIA DLSS Frame Generation (GeForce RTX 40/50)', 'NVIDIA DLSS Frame Generation (GeForce RTX 40/50)', 'NVIDIA DLSS Frame Generation (GeForce RTX 40/50)', 'NVIDIA DLSS Frame Generation (GeForce RTX 40/50)'),
    'Español': L(
        'Español', 'Español', 'Español', 'Español', 'Español', 'Español'),
    'Português': L(
        'Português', 'Português', 'Português', 'Português', 'Português', 'Português'),
    'Français': L(
        'Français', 'Français', 'Français', 'Français', 'Français', 'Français'),
    'Русский': L(
        'Русский', 'Русский', 'Русский', 'Русский', 'Русский', 'Русский'),
    'Deutsch': L(
        'Deutsch', 'Deutsch', 'Deutsch', 'Deutsch', 'Deutsch', 'Deutsch'),
    'Italiano': L(
        'Italiano', 'Italiano', 'Italiano', 'Italiano', 'Italiano', 'Italiano'),
    '日本語': L(
        '日本語', '日本語', '日本語', '日本語', '日本語', '日本語'),
    "Drake's Fortune": L(
        "Drake's Fortune", "Drake's Fortune", "Drake's Fortune", "Drake's Fortune", "Drake's Fortune", "Drake's Fortune"),
    'Among Thieves': L(
        'Among Thieves', 'Among Thieves', 'Among Thieves', 'Among Thieves', 'Among Thieves', 'Among Thieves'),
    "Drake's Deception": L(
        "Drake's Deception", "Drake's Deception", "Drake's Deception", "Drake's Deception", "Drake's Deception", "Drake's Deception"),
    'You are at this checkpoint.': L(
        'Estás en este punto de control.', 'Você está neste checkpoint.', 'Vous êtes à ce point de contrôle.', 'Du bist an diesem Checkpoint.', 'Sei a questo checkpoint.', 'このチェックポイントにいます。'),
    'Go to {}?': L(
        '¿Ir a {}?', 'Ir para {}?', 'Aller à {} ?', 'Zu {} springen?', 'Vai a {}?', '{} に移動しますか？'),
    'The menu opens with a key of the keyboard.': L(
        'El menú se abre con una tecla del teclado.', 'O menu abre com uma tecla do teclado.', 'Le menu s’ouvre avec une touche du clavier.', 'Das Menü öffnet sich mit einer Taste der Tastatur.', 'Il menu si apre con un tasto della tastiera.', 'メニューはキーボードのキーで開きます。'),
    'How far the camera turns for a mouse movement.': L(
        'Cuánto gira la cámara con cada movimiento del ratón.', 'Quanto a câmera gira a cada movimento do mouse.', 'De combien la caméra tourne pour un mouvement de la souris.', 'Wie weit sich die Kamera bei einer Mausbewegung dreht.', 'Di quanto ruota la telecamera a ogni movimento del mouse.', 'マウスを動かしたときにカメラが回る量です。'),
    'Times the mouse sensitivity while aiming (right mouse button or L2): 1.00 turns as fast as looking around, 0.50 half as fast for finer aim.': L(
        'Multiplica la sensibilidad del ratón al apuntar (botón derecho del ratón o L2): 1.00 gira igual de rápido que al mirar alrededor, 0.50 a la mitad para apuntar con más precisión.', 'Multiplica a sensibilidade do mouse ao mirar (botão direito do mouse ou L2): 1.00 gira tão rápido quanto ao olhar ao redor, 0.50 metade da velocidade, para uma mira mais precisa.', 'Multiplie la sensibilité de la souris en visant (bouton droit de la souris ou L2) : 1.00 tourne aussi vite qu’en regardant autour de soi, 0.50 deux fois moins vite pour un tir plus précis.', 'Faktor für die Mausempfindlichkeit beim Zielen (rechte Maustaste oder L2): 1.00 dreht so schnell wie beim Umsehen, 0.50 halb so schnell für genaueres Zielen.', 'Moltiplica la sensibilità del mouse durante la mira (tasto destro del mouse o L2): 1.00 ruota veloce come quando ti guardi intorno, 0.50 a metà velocità per mirare con più precisione.', '照準中のマウス感度の倍率です（マウスの右ボタンまたは L2）。1.00 は見回すときと同じ速さ、0.50 は半分の速さで、より細かく狙えます。'),
    'Times the up and down speed of the normal camera only (not while aiming). That camera moves up and down along the game’s own arc, as with the right stick, which is slower than turning sideways; 2 to 4 brings it close.': L(
        'Multiplica la velocidad vertical de la cámara normal solamente (no al apuntar). Esa cámara sube y baja siguiendo el arco propio del juego, como con el stick derecho, que es más lento que girar hacia los lados; de 2 a 4 se acerca.', 'Multiplica a velocidade vertical apenas da câmera normal (não ao mirar). Essa câmera sobe e desce seguindo o arco do próprio jogo, como com o analógico direito, o que é mais lento do que girar para os lados; de 2 a 4 chega perto.', 'Multiplie la vitesse verticale de la caméra normale uniquement (pas en visant). Cette caméra monte et descend selon l’arc propre au jeu, comme avec le stick droit, ce qui est plus lent que de tourner sur le côté ; de 2 à 4 s’en rapproche.', 'Faktor für die Auf-und-ab-Geschwindigkeit nur der normalen Kamera (nicht beim Zielen). Diese Kamera bewegt sich entlang des eigenen Bogens des Spiels auf und ab, wie mit dem rechten Stick, und damit langsamer als seitliches Drehen; 2 bis 4 kommt dem nahe.', 'Moltiplica la velocità verso l’alto e verso il basso della sola telecamera normale (non durante la mira). Questa telecamera si muove in verticale lungo l’arco del gioco, come con lo stick destro, ed è più lenta della rotazione laterale; da 2 a 4 si avvicina.', '通常のカメラ（照準中を除く）の上下方向の速度の倍率です。このカメラはゲーム本来の弧に沿って上下に動き、右スティックの操作と同じで横回転より遅くなります。2〜4 で近づきます。'),
    'Cross (A), Enter or a click, then press a key or a mouse button (the wheel counts too); Esc cancels. Left and right choose the first or the second binding; Square (X), Delete or a click on the small x removes it.': L(
        'Cruz (A), Intro o un clic, y luego pulsa una tecla o un botón del ratón (la rueda también cuenta); Esc cancela. Izquierda y derecha eligen la primera o la segunda asignación; Cuadrado (X), Supr o un clic en la x pequeña la quita.', 'Cruz (A), Enter ou um clique, depois pressione uma tecla ou um botão do mouse (a roda também vale); Esc cancela. Esquerda e direita escolhem a primeira ou a segunda atribuição; Quadrado (X), Delete ou um clique no x pequeno a remove.', 'Croix (A), Entrée ou un clic, puis appuyez sur une touche ou un bouton de la souris (la molette compte aussi) ; Échap annule. Gauche et droite choisissent la première ou la seconde affectation ; Carré (X), Suppr ou un clic sur le petit x la supprime.', 'Kreuz (A), Eingabe oder ein Klick, dann eine Taste oder Maustaste drücken (das Rad zählt auch); Esc bricht ab. Links und rechts wählen die erste oder zweite Belegung; Quadrat (X), Entf oder ein Klick auf das kleine x entfernt sie.', 'Croce (A), Invio o un clic, poi premi un tasto o un pulsante del mouse (conta anche la rotella); Esc annulla. Sinistra e destra scelgono la prima o la seconda assegnazione; Quadrato (X), Canc o un clic sulla piccola x la rimuove.', 'バツ（A）、Enter、またはクリックしてから、キーまたはマウスのボタンを押します（ホイールも使えます）。Esc でキャンセルします。左右で1つ目か2つ目の割り当てを選び、シカク（X）、Delete、または小さな x のクリックで削除します。'),
    'Menu': L(
        'Menú', 'Menu', 'Menu', 'Menü', 'Menu', 'メニュー'),
    'The key that opens and closes this menu; L3 + R3 on the controller does too, unless that is turned off in the Controller group. Cross (A), Enter or a click, then press the key; Esc cancels.': L(
        'La tecla que abre y cierra este menú; L3 + R3 en el mando también lo hace, salvo que lo desactives en el grupo Control. Cruz (A), Intro o un clic, y luego pulsa la tecla; Esc cancela.', 'A tecla que abre e fecha este menu; L3 + R3 no controle também faz isso, a menos que seja desligado no grupo Controle. Cruz (A), Enter ou um clique, depois pressione a tecla; Esc cancela.', 'La touche qui ouvre et ferme ce menu ; L3 + R3 sur la manette le fait aussi, sauf si vous le désactivez dans le groupe Manette. Croix (A), Entrée ou un clic, puis appuyez sur la touche ; Échap annule.', 'Die Taste, die dieses Menü öffnet und schließt; L3 + R3 am Controller tut das auch, sofern es in der Gruppe Controller nicht ausgeschaltet ist. Kreuz (A), Eingabe oder ein Klick, dann die Taste drücken; Esc bricht ab.', 'Il tasto che apre e chiude questo menu; L3 + R3 sul controller fa lo stesso, a meno che non sia disattivato nel gruppo Controller. Croce (A), Invio o un clic, poi premi il tasto; Esc annulla.', 'このメニューを開閉するキーです。「コントローラー」グループでオフにしない限り、コントローラーの L3 + R3 でも開閉できます。バツ（A）、Enter、またはクリックしてからキーを押します。Esc でキャンセルします。'),
    'Set by the environment: {}': L(
        'Definido por el entorno: {}', 'Definido pelo ambiente: {}', 'Défini par l’environnement : {}', 'Von der Umgebung gesetzt: {}', 'Impostato dall’ambiente: {}', '環境変数で設定済み: {}'),
    'Applies after restarting the game': L(
        'Se aplica tras reiniciar el juego', 'Vale depois de reiniciar o jogo', 'S’applique après le redémarrage du jeu', 'Gilt nach einem Neustart des Spiels', 'Vale dopo il riavvio del gioco', 'ゲームの再起動後に適用されます'),
    'Rendering {}': L(
        'Renderizando a {}', 'Renderizando em {}', 'Rendu en {}', 'Rendert mit {}', 'Rendering a {}', 'レンダリング: {}'),
    'Uncharted — settings': L(
        'Uncharted — ajustes', 'Uncharted — configurações', 'Uncharted — réglages', 'Uncharted — Einstellungen', 'Uncharted — impostazioni', 'Uncharted — 設定'),
    'The settings file could not be written: changes hold until the game ends.': L(
        'No se pudo escribir el archivo de ajustes: los cambios valen hasta que termine el juego.', 'Não foi possível gravar o arquivo de configurações: as mudanças valem até o jogo terminar.', 'Le fichier de réglages n’a pas pu être écrit : les changements tiennent jusqu’à la fin du jeu.', 'Die Einstellungsdatei konnte nicht geschrieben werden: Änderungen gelten, bis das Spiel beendet wird.', 'Non è stato possibile scrivere il file delle impostazioni: le modifiche valgono fino alla fine del gioco.', '設定ファイルを書き込めませんでした。変更はゲームを終了するまで有効です。'),
    '{} change applies after restarting the game': L(
        '{} cambio se aplica tras reiniciar el juego', '{} mudança vale depois de reiniciar o jogo', '{} changement s’applique après le redémarrage du jeu', '{} Änderung gilt nach einem Neustart des Spiels', '{} modifica vale dopo il riavvio del gioco', '{} 件の変更はゲームの再起動後に適用されます'),
    '{} changes apply after restarting the game': L(
        '{} cambios se aplican tras reiniciar el juego', '{} mudanças valem depois de reiniciar o jogo', '{} changements s’appliquent après le redémarrage du jeu', '{} Änderungen gelten nach einem Neustart des Spiels', '{} modifiche valgono dopo il riavvio del gioco', '{} 件の変更はゲームの再起動後に適用されます'),
    'L1 / R1 or Q / E: page    Left / Right: change    Circle (B) or Esc: close': L(
        'L1 / R1 o Q / E: página    Izquierda / Derecha: cambiar    Círculo (B) o Esc: cerrar', 'L1 / R1 ou Q / E: página    Esquerda / Direita: alterar    Círculo (B) ou Esc: fechar', 'L1 / R1 ou Q / E : page    Gauche / Droite : changer    Rond (B) ou Échap : fermer', 'L1 / R1 oder Q / E: Seite    Links / Rechts: ändern    Kreis (B) oder Esc: schließen', 'L1 / R1 o Q / E: pagina    Sinistra / Destra: cambia    Cerchio (B) o Esc: chiudi', 'L1 / R1 または Q / E: ページ    左 / 右: 変更    マル（B）または Esc: 閉じる'),
    'Continue': L(
        'Continuar', 'Continuar', 'Continuer', 'Weiter', 'Continua', '続ける'),
    'Quit game': L(
        'Salir del juego', 'Sair do jogo', 'Quitter le jeu', 'Spiel beenden', 'Esci dal gioco', 'ゲームを終了'),
    'Restart the game now? It starts again with the new settings; Continue goes on from your last checkpoint.': L(
        '¿Reiniciar el juego ahora? Empieza de nuevo con los ajustes nuevos; Continuar sigue desde tu último punto de control.', 'Reiniciar o jogo agora? Ele começa de novo com as novas configurações; Continuar segue do seu último checkpoint.', 'Redémarrer le jeu maintenant ? Il repart avec les nouveaux réglages ; Continuer reprend à votre dernier point de contrôle.', 'Spiel jetzt neu starten? Es startet mit den neuen Einstellungen erneut; Weiter macht ab deinem letzten Checkpoint weiter.', 'Riavviare il gioco ora? Riparte con le nuove impostazioni; Continua riprende dal tuo ultimo checkpoint.', 'ゲームを今すぐ再起動しますか？新しい設定で再び起動し、「続ける」で最後のチェックポイントから再開します。'),
    'Restart': L(
        'Reiniciar', 'Reiniciar', 'Redémarrer', 'Neu starten', 'Riavvia', '再起動'),
    'Restart now? Continue goes on from your last checkpoint.': L(
        '¿Reiniciar ahora? Continuar sigue desde tu último punto de control.', 'Reiniciar agora? Continuar segue do seu último checkpoint.', 'Redémarrer maintenant ? Continuer reprend à votre dernier point de contrôle.', 'Jetzt neu starten? Weiter macht ab deinem letzten Checkpoint weiter.', 'Riavviare ora? Continua riprende dal tuo ultimo checkpoint.', '今すぐ再起動しますか？「続ける」で最後のチェックポイントから再開します。'),
    'Type on the keyboard: Enter saves, Esc cancels.': L(
        'Escribe con el teclado: Intro guarda, Esc cancela.', 'Digite no teclado: Enter salva, Esc cancela.', 'Saisissez au clavier : Entrée enregistre, Échap annule.', 'Mit der Tastatur eingeben: Eingabe speichert, Esc bricht ab.', 'Scrivi con la tastiera: Invio salva, Esc annulla.', 'キーボードで入力します。Enter で保存、Esc でキャンセルします。'),
    'Quit the game? Progress since the last checkpoint is lost.': L(
        '¿Salir del juego? Se pierde el progreso desde el último punto de control.', 'Sair do jogo? O progresso desde o último checkpoint será perdido.', 'Quitter le jeu ? La progression depuis le dernier point de contrôle sera perdue.', 'Spiel beenden? Der Fortschritt seit dem letzten Checkpoint geht verloren.', 'Uscire dal gioco? Il progresso dall’ultimo checkpoint andrà perso.', 'ゲームを終了しますか？最後のチェックポイント以降の進行状況は失われます。'),
    'FPS counter': L(
        'Contador de FPS', 'Contador de FPS', 'Compteur de FPS', 'FPS-Zähler', 'Contatore FPS', 'FPS カウンター'),
    'Full panel': L(
        'Panel completo', 'Painel completo', 'Panneau complet', 'Vollständiges Panel', 'Pannello completo', 'フルパネル'),
    'Minimal': L(
        'Mínimo', 'Mínimo', 'Minimal', 'Minimal', 'Minimo', '最小'),
    'Standard': L(
        'Estándar', 'Padrão', 'Standard', 'Standard', 'Standard', '標準'),
    'Everything': L(
        'Todo', 'Tudo', 'Tout', 'Alles', 'Tutto', 'すべて'),
    'Custom': L(
        'Personalizado', 'Personalizado', 'Personnalisé', 'Benutzerdefiniert', 'Personalizzato', 'カスタム'),
    '60 frames': L(
        '60 cuadros', '60 quadros', '60 images', '60 Bilder', '60 fotogrammi', '60 フレーム'),
    '120 frames': L(
        '120 cuadros', '120 quadros', '120 images', '120 Bilder', '120 fotogrammi', '120 フレーム'),
    '240 frames': L(
        '240 cuadros', '240 quadros', '240 images', '240 Bilder', '240 fotogrammi', '240 フレーム'),
    '480 frames': L(
        '480 cuadros', '480 quadros', '480 images', '480 Bilder', '480 fotogrammi', '480 フレーム'),
    "Drake's journal": L(
        'Diario de Drake', 'Diário do Drake', 'Journal de Drake', 'Drakes Tagebuch', 'Diario di Drake', 'ドレイクの手帳'),
    'Classic': L(
        'Clásico', 'Clássico', 'Classique', 'Klassisch', 'Classico', 'クラシック'),
    'Automatic (Windows)': L(
        'Automático (Windows)', 'Automático (Windows)', 'Automatique (Windows)', 'Automatisch (Windows)', 'Automatico (Windows)', '自動 (Windows)'),
    'Hand-drawn (coloured halos)': L(
        'Dibujado a mano (halos de colores)', 'Desenhado à mão (halos coloridos)', 'Dessiné à la main (halos colorés)', 'Handgezeichnet (farbige Lichthöfe)', 'Disegnato a mano (aloni colorati)', '手描き（色付きの光彩）'),
    'Dark buttons (coloured letters)': L(
        'Botones oscuros (letras de colores)', 'Botões escuros (letras coloridas)', 'Boutons sombres (lettres colorées)', 'Dunkle Tasten (farbige Buchstaben)', 'Pulsanti scuri (lettere colorate)', 'ダークなボタン（色付きの文字）'),
    'Frames': L(
        'Cuadros', 'Quadros', 'Images', 'Bilder', 'Fotogrammi', 'フレーム'),
    'Performance display': L(
        'Indicador de rendimiento', 'Indicador de desempenho', 'Affichage des performances', 'Leistungsanzeige', 'Indicatore delle prestazioni', 'パフォーマンス表示'),
    'The corner of the screen the performance display sits in.': L(
        'La esquina de la pantalla donde está el indicador de rendimiento.', 'O canto da tela em que fica o indicador de desempenho.', 'Le coin de l’écran où se trouve l’affichage des performances.', 'Die Bildschirmecke, in der die Leistungsanzeige sitzt.', 'L’angolo dello schermo in cui si trova l’indicatore delle prestazioni.', 'パフォーマンス表示を置く画面の隅です。'),
    'Size': L(
        'Tamaño', 'Tamanho', 'Taille', 'Größe', 'Dimensione', 'サイズ'),
    'The size of the performance display, in percent; the Menu size applies on top of it.': L(
        'El tamaño del indicador de rendimiento, en porcentaje; el tamaño del menú se aplica además.', 'O tamanho do indicador de desempenho, em porcentagem; o tamanho do menu vale por cima.', 'La taille de l’affichage des performances, en pourcentage ; la taille du menu s’y ajoute.', 'Die Größe der Leistungsanzeige in Prozent; die Menügröße gilt zusätzlich.', 'La dimensione dell’indicatore delle prestazioni, in percentuale; la dimensione del menu si applica in aggiunta.', 'パフォーマンス表示の大きさ（％）です。メニューの大きさがさらに掛かります。'),
    'Background': L(
        'Fondo', 'Fundo', 'Arrière-plan', 'Hintergrund', 'Sfondo', '背景'),
    'How strong the dark background behind the performance display is: 0% shows the numbers alone, over the picture.': L(
        'La intensidad del fondo oscuro detrás del indicador de rendimiento: 0% muestra solo los números, sobre la imagen.', 'A intensidade do fundo escuro atrás do indicador de desempenho: 0% mostra só os números, sobre a imagem.', 'L’opacité du fond sombre derrière l’affichage des performances : 0 % montre les chiffres seuls, sur l’image.', 'Wie stark der dunkle Hintergrund hinter der Leistungsanzeige ist: 0 % zeigt nur die Zahlen, über dem Bild.', 'L’intensità dello sfondo scuro dietro l’indicatore delle prestazioni: 0% mostra solo i numeri, sopra l’immagine.', 'パフォーマンス表示の後ろの暗い背景の濃さです。0％ なら数字だけが映像の上に表示されます。'),
    'Panel shows': L(
        'El panel muestra', 'O painel mostra', 'Le panneau affiche', 'Panel zeigt', 'Il pannello mostra', 'パネルの表示内容'),
    "What the full panel shows. Minimal: the frame rate, its lows and the graph. Standard adds the graphics card, the processor, memory and the picture. Everything adds the engine's own timings and the hardware names. Custom: choose each part below. What is not shown is not measured.": L(
        'Lo que muestra el panel completo. Mínimo: la frecuencia de cuadros, sus mínimos y la gráfica. Estándar añade la tarjeta gráfica, el procesador, la memoria y la imagen. Todo añade los tiempos propios del motor y los nombres del hardware. Personalizado: elige cada parte abajo. Lo que no se muestra no se mide.', 'O que o painel completo mostra. Mínimo: a taxa de quadros, seus mínimos e o gráfico. Padrão acrescenta a placa de vídeo, o processador, a memória e a imagem. Tudo acrescenta os tempos do próprio motor e os nomes do hardware. Personalizado: escolha cada parte abaixo. O que não é mostrado não é medido.', 'Ce qu’affiche le panneau complet. Minimal : la fréquence d’images, ses creux et le graphique. Standard ajoute la carte graphique, le processeur, la mémoire et l’image. Tout ajoute les temps propres au moteur et les noms du matériel. Personnalisé : choisissez chaque partie ci-dessous. Ce qui n’est pas affiché n’est pas mesuré.', 'Was das vollständige Panel zeigt. Minimal: die Bildrate, ihre Tiefstwerte und die Grafik. Standard ergänzt Grafikkarte, Prozessor, Speicher und das Bild. Alles ergänzt die eigenen Zeiten der Engine und die Hardwarenamen. Benutzerdefiniert: Wähle unten jeden Teil einzeln. Was nicht angezeigt wird, wird nicht gemessen.', 'Cosa mostra il pannello completo. Minimo: la frequenza dei fotogrammi, i suoi minimi e il grafico. Standard aggiunge la scheda video, il processore, la memoria e l’immagine. Tutto aggiunge i tempi propri del motore e i nomi dell’hardware. Personalizzato: scegli ogni parte qui sotto. Ciò che non viene mostrato non viene misurato.', 'フルパネルに表示する内容です。最小: フレームレート、その最低値、グラフ。標準: これにグラフィックスカード、プロセッサ、メモリ、映像の情報を追加。すべて: さらにエンジン独自の処理時間とハードウェア名を追加。カスタム: 下で各項目を選びます。表示しない項目は計測もしません。'),
    'Lows': L(
        'Mínimos', 'Mínimos', 'Creux', 'Tiefstwerte', 'Minimi', '最低値'),
    'average': L(
        'media', 'média', 'moyenne', 'Durchschnitt', 'media', 'アベレージ'),
    'BENCHMARK': L(
        'PRUEBA DE RENDIMIENTO', 'TESTE DE DESEMPENHO', 'TEST DE PERFORMANCE', 'BENCHMARK', 'BENCHMARK', 'ベンチマーク'),
    'Scene': L(
        'Escena', 'Cena', 'Scène', 'Szene', 'Scena', 'シーン'),
    'Frames over 33 ms': L(
        'Cuadros de más de 33 ms', 'Quadros acima de 33 ms', 'Images de plus de 33 ms', 'Bilder über 33 ms', 'Fotogrammi oltre 33 ms', '33 ms を超えたフレーム'),
    'Textures': L(
        'Texturas', 'Texturas', 'Textures', 'Texturen', 'Texture', 'テクスチャ'),
    'evict %.0f/s': L(
        'quitadas %.0f/s', 'removidas %.0f/s', 'évincées %.0f/s', 'verdrängt %.0f/s', 'rimosse %.0f/s', '解放 %.0f/秒'),
    'again %.0f/s': L(
        'de nuevo %.0f/s', 'de novo %.0f/s', 'refaites %.0f/s', 'erneut %.0f/s', 'di nuovo %.0f/s', '再作成 %.0f/秒'),
    'stalls %.1f/s': L(
        'paradas %.1f/s', 'paradas %.1f/s', 'blocages %.1f/s', 'Stocker %.1f/s', 'blocchi %.1f/s', '停止 %.1f/秒'),
    'The frame rate of the slowest 1% and 0.1% of the frames of the last ten seconds, and the longest frame of the last second.': L(
        'La frecuencia de cuadros del 1% y del 0.1% más lentos de los cuadros de los últimos diez segundos, y el cuadro más largo del último segundo.', 'A taxa de quadros do 1% e do 0.1% mais lentos dos quadros dos últimos dez segundos, e o quadro mais longo do último segundo.', 'La fréquence d’images des 1 % et 0,1 % d’images les plus lentes des dix dernières secondes, et l’image la plus longue de la dernière seconde.', 'Die Bildrate der langsamsten 1 % und 0,1 % der Bilder der letzten zehn Sekunden sowie das längste Bild der letzten Sekunde.', 'La frequenza dei fotogrammi dell’1% e dello 0.1% più lenti dei fotogrammi degli ultimi dieci secondi, e il fotogramma più lungo dell’ultimo secondo.', '直近10秒間で最も遅い1％と0.1％のフレームのフレームレートと、直近1秒間で最も長かったフレームです。'),
    'Frame-time graph': L(
        'Gráfica de tiempo de cuadro', 'Gráfico de tempo de quadro', 'Graphique du temps d’image', 'Frametime-Grafik', 'Grafico del tempo di fotogramma', 'フレームタイムのグラフ'),
    "The game's frame times as a line: a spike is a hitch.": L(
        'Los tiempos de cuadro del juego como una línea: un pico es un tirón.', 'Os tempos de quadro do jogo como uma linha: um pico é uma engasgada.', 'Les temps d’image du jeu sous forme de ligne : un pic est une saccade.', 'Die Frametimes des Spiels als Linie: Ein Ausschlag ist ein Ruckler.', 'I tempi di fotogramma del gioco come linea: un picco è uno scatto.', 'ゲームのフレームタイムを線で表示します。山がカクつきです。'),
    'Graphics card': L(
        'Tarjeta gráfica', 'Placa de vídeo', 'Carte graphique', 'Grafikkarte', 'Scheda video', 'グラフィックスカード'),
    'How busy the graphics card is.': L(
        'Cuánto trabaja la tarjeta gráfica.', 'Quão ocupada está a placa de vídeo.', 'Le niveau de charge de la carte graphique.', 'Wie ausgelastet die Grafikkarte ist.', 'Quanto è occupata la scheda video.', 'グラフィックスカードの使用率です。'),
    'Video memory': L(
        'Memoria de vídeo', 'Memória de vídeo', 'Mémoire vidéo', 'Videospeicher', 'Memoria video', 'ビデオメモリ'),
    "The graphics card's memory in use, its size and the game's share.": L(
        'La memoria de la tarjeta gráfica en uso, su tamaño y la parte del juego.', 'A memória da placa de vídeo em uso, seu tamanho e a parte do jogo.', 'La mémoire de la carte graphique utilisée, sa taille et la part du jeu.', 'Der belegte Speicher der Grafikkarte, seine Größe und der Anteil des Spiels.', 'La memoria della scheda video in uso, la sua dimensione e la quota del gioco.', 'グラフィックスカードのメモリ使用量、その容量、ゲームの使用分です。'),
    'Processor': L(
        'Procesador', 'Processador', 'Processeur', 'Prozessor', 'Processore', 'プロセッサ'),
    "How busy the processor is, and the game's share.": L(
        'Cuánto trabaja el procesador y la parte del juego.', 'Quão ocupado está o processador e a parte do jogo.', 'Le niveau de charge du processeur et la part du jeu.', 'Wie ausgelastet der Prozessor ist, und der Anteil des Spiels.', 'Quanto è occupato il processore e la quota del gioco.', 'プロセッサの使用率と、ゲームの使用分です。'),
    'Memory': L(
        'Memoria', 'Memória', 'Mémoire', 'Arbeitsspeicher', 'Memoria', 'メモリ'),
    "The PC's memory in use, its size and the game's share.": L(
        'La memoria del PC en uso, su tamaño y la parte del juego.', 'A memória do PC em uso, seu tamanho e a parte do jogo.', 'La mémoire du PC utilisée, sa taille et la part du jeu.', 'Der belegte Arbeitsspeicher des PCs, seine Größe und der Anteil des Spiels.', 'La memoria del PC in uso, la sua dimensione e la quota del gioco.', 'PC のメモリ使用量、その容量、ゲームの使用分です。'),
    'Temperatures, power and clock': L(
        'Temperaturas, consumo y reloj', 'Temperaturas, consumo e clock', 'Températures, consommation et fréquence', 'Temperaturen, Leistungsaufnahme und Takt', 'Temperature, consumo e clock', '温度・消費電力・クロック'),
    "The graphics card's temperature and power draw and the processor's temperature beside their load, and the graphics card's clock beside its name. Not every PC reports all of them.": L(
        'La temperatura y el consumo de la tarjeta gráfica y la temperatura del procesador junto a su carga, y el reloj de la tarjeta gráfica junto a su nombre. No todos los PC informan de todo.', 'A temperatura e o consumo da placa de vídeo e a temperatura do processador ao lado da carga deles, e o clock da placa de vídeo ao lado do nome. Nem todo PC informa tudo isso.', 'La température et la consommation de la carte graphique et la température du processeur à côté de leur charge, et la fréquence de la carte graphique à côté de son nom. Tous les PC ne les indiquent pas tous.', 'Temperatur und Leistungsaufnahme der Grafikkarte sowie die Temperatur des Prozessors neben ihrer Auslastung, und der Takt der Grafikkarte neben ihrem Namen. Nicht jeder PC meldet alles.', 'La temperatura e il consumo della scheda video e la temperatura del processore accanto al loro carico, e il clock della scheda video accanto al nome. Non tutti i PC li riportano tutti.', 'グラフィックスカードの温度と消費電力、プロセッサの温度を使用率の横に、グラフィックスカードのクロックを名前の横に表示します。すべてを報告しない PC もあります。'),
    'The anti-aliasing, the render size, frame generation, the presentation and HDR.': L(
        'El suavizado de bordes, el tamaño de renderizado, la generación de cuadros, la presentación y el HDR.', 'O antisserrilhamento, o tamanho de renderização, a geração de quadros, a apresentação e o HDR.', 'L’anticrénelage, la taille de rendu, la génération d’images, la présentation et le HDR.', 'Die Kantenglättung, die Renderauflösung, die Frame-Generierung, die Darstellung und HDR.', 'L’antialiasing, la dimensione di rendering, la generazione di fotogrammi, la presentazione e l’HDR.', 'アンチエイリアス、レンダリングサイズ、フレーム生成、表示方式、HDR。'),
    'Engine': L(
        'Motor', 'Motor', 'Moteur', 'Engine', 'Motore', 'エンジン'),
    "The port's own timings: the graphics card's work per frame, shaders built while playing, waits.": L(
        'Los tiempos propios del port: el trabajo de la tarjeta gráfica por cuadro, los shaders creados mientras juegas, las esperas.', 'Os tempos do próprio port: o trabalho da placa de vídeo por quadro, os shaders criados durante o jogo, as esperas.', 'Les temps propres au portage : le travail de la carte graphique par image, les shaders construits pendant le jeu, les attentes.', 'Die eigenen Zeiten des Ports: die Arbeit der Grafikkarte pro Bild, beim Spielen erstellte Shader, Wartezeiten.', 'I tempi propri del port: il lavoro della scheda video per fotogramma, gli shader creati durante il gioco, le attese.', 'このポート独自の計測値です。1フレームあたりのグラフィックスカードの処理、プレイ中に作られたシェーダー、待ち時間。'),
    'Hardware names': L(
        'Nombres del hardware', 'Nomes do hardware', 'Noms du matériel', 'Hardwarenamen', 'Nomi dell’hardware', 'ハードウェア名'),
    'The names of the graphics card and the processor.': L(
        'Los nombres de la tarjeta gráfica y del procesador.', 'Os nomes da placa de vídeo e do processador.', 'Les noms de la carte graphique et du processeur.', 'Die Namen von Grafikkarte und Prozessor.', 'I nomi della scheda video e del processore.', 'グラフィックスカードとプロセッサの名前です。'),
    'Graph height': L(
        'Altura de la gráfica', 'Altura do gráfico', 'Hauteur du graphique', 'Grafikhöhe', 'Altezza del grafico', 'グラフの高さ'),
    'The height of the frame-time graph, in percent of its normal height.': L(
        'La altura de la gráfica de tiempo de cuadro, en porcentaje de su altura normal.', 'A altura do gráfico de tempo de quadro, em porcentagem da altura normal.', 'La hauteur du graphique du temps d’image, en pourcentage de sa hauteur normale.', 'Die Höhe der Frametime-Grafik in Prozent ihrer normalen Höhe.', 'L’altezza del grafico del tempo di fotogramma, in percentuale della sua altezza normale.', 'フレームタイムのグラフの高さを、通常の高さに対する割合（％）で指定します。'),
    'Graph length': L(
        'Longitud de la gráfica', 'Comprimento do gráfico', 'Longueur du graphique', 'Grafiklänge', 'Lunghezza del grafico', 'グラフの長さ'),
    'How many of the last frames the graph shows.': L(
        'Cuántos de los últimos cuadros muestra la gráfica.', 'Quantos dos últimos quadros o gráfico mostra.', 'Combien des dernières images le graphique montre.', 'Wie viele der letzten Bilder die Grafik zeigt.', 'Quanti degli ultimi fotogrammi mostra il grafico.', 'グラフに表示する直近のフレーム数です。'),
    'Journal look': L(
        'Aspecto del diario', 'Aparência do diário', 'Aspect du journal', 'Aussehen des Tagebuchs',
        'Aspetto del diario', '手帳の見た目'),
    "How strongly the text of Drake's journal stands out from its paper: the paper as it is, a lighter wash behind the text, or stronger ink on a lighter sheet.": L(
        'Cuánto destaca el texto del diario de Drake sobre su papel: el papel tal cual, un fondo más claro detrás del texto o tinta más fuerte sobre una hoja más clara.',
        'O quanto o texto do diário do Drake se destaca do papel: o papel como é, um fundo mais claro atrás do texto ou tinta mais forte em uma folha mais clara.',
        'À quel point le texte du journal de Drake ressort sur son papier : le papier tel quel, un fond plus clair derrière le texte, ou une encre plus forte sur une feuille plus claire.',
        'Wie stark sich der Text in Drakes Tagebuch vom Papier abhebt: das Papier, wie es ist, ein hellerer Grund hinter dem Text oder kräftigere Tinte auf einem helleren Blatt.',
        'Quanto il testo del diario di Drake risalta sulla carta: la carta così com’è, uno sfondo più chiaro dietro il testo oppure inchiostro più forte su un foglio più chiaro.',
        'ドレイクの手帳の文字が紙からどれだけ際立つかを選びます。紙そのまま、文字の後ろを明るく、または明るい紙に濃いインク。'),
    'A: ink on the paper': L(
        'A: tinta sobre el papel', 'A: tinta sobre o papel', 'A : encre sur le papier', 'A: Tinte auf dem Papier',
        'A: inchiostro sulla carta', 'A: 紙にインク'),
    'B: lighter behind the text': L(
        'B: más claro detrás del texto', 'B: mais claro atrás do texto', 'B : plus clair derrière le texte',
        'B: heller hinter dem Text', 'B: più chiaro dietro il testo', 'B: 文字の後ろを明るく'),
    'C: stronger ink, lighter paper': L(
        'C: tinta más fuerte, papel más claro', 'C: tinta mais forte, papel mais claro',
        'C : encre plus forte, papier plus clair', 'C: kräftigere Tinte, helleres Papier',
        'C: inchiostro più forte, carta più chiara', 'C: 濃いインク、明るい紙'),
    'Performance display look': L(
        'Aspecto del indicador de rendimiento', 'Aparência do indicador de desempenho', 'Aspect de l’affichage des performances', 'Aussehen der Leistungsanzeige', 'Aspetto dell’indicatore prestazioni', 'パフォーマンス表示の見た目'),
    "How the performance display looks, whatever the Menu style. Classic: a dark card with a gold accent. Uncharted: no card; the numbers in the game's own font with a soft shadow, the graph a thin line. Minimal: only the frame rate (and the frame time with the full panel), small, with a dark outline.": L(
        'El aspecto del indicador de rendimiento, sea cual sea el estilo del menú. Clásico: una tarjeta oscura con un detalle dorado. Uncharted: sin tarjeta; los números en la fuente del propio juego con una sombra suave, el gráfico como una línea fina. Mínimo: solo los FPS (y el tiempo de fotograma con el panel completo), pequeños, con un contorno oscuro.', 'A aparência do indicador de desempenho, seja qual for o estilo do menu. Clássico: um cartão escuro com um detalhe dourado. Uncharted: sem cartão; os números na fonte do próprio jogo com uma sombra suave, o gráfico como uma linha fina. Mínimo: só os FPS (e o tempo de quadro com o painel completo), pequenos, com um contorno escuro.', 'L’aspect de l’affichage des performances, quel que soit le style du menu. Classique : une carte sombre avec un accent doré. Uncharted : sans carte ; les chiffres dans la police du jeu avec une ombre douce, le graphique en trait fin. Minimal : seulement les FPS (et le temps de trame avec le panneau complet), petits, avec un contour sombre.', 'Wie die Leistungsanzeige aussieht, unabhängig vom Menüstil. Klassisch: eine dunkle Karte mit goldenem Akzent. Uncharted: ohne Karte; die Zahlen in der Schrift des Spiels mit weichem Schatten, der Graph als dünne Linie. Minimal: nur die Bildrate (und die Frame-Zeit bei der vollständigen Anzeige), klein, mit dunkler Kontur.', 'L’aspetto dell’indicatore prestazioni, qualunque sia lo stile del menu. Classico: una scheda scura con un dettaglio dorato. Uncharted: senza scheda; i numeri nel carattere del gioco con un’ombra morbida, il grafico come una linea sottile. Minimo: solo gli FPS (e il tempo di fotogramma con il pannello completo), piccoli, con un contorno scuro.', 'メニューのスタイルに関係なく、パフォーマンス表示の見た目を選びます。クラシック: 金色のアクセントのある暗いカード。Uncharted: カードなしで、数字はゲーム自身のフォントにやわらかい影、グラフは細い線。ミニマル: フレームレート（フルパネル時はフレーム時間も）だけを小さく、暗い縁取りで表示します。'),
    'Number tint': L(
        'Tono de los números', 'Tom dos números', 'Teinte des chiffres', 'Farbton der Zahlen', 'Tinta dei numeri', '数字の色合い'),
    "The colour of the Uncharted look's numbers: white, or a warm sepia like ink on parchment.": L(
        'El color de los números del aspecto Uncharted: blanco, o un sepia cálido como tinta sobre pergamino.', 'A cor dos números da aparência Uncharted: branco, ou um sépia quente como tinta em pergaminho.', 'La couleur des chiffres de l’aspect Uncharted : blanc, ou un sépia chaud comme de l’encre sur du parchemin.', 'Die Farbe der Zahlen im Uncharted-Aussehen: Weiß oder ein warmes Sepia wie Tinte auf Pergament.', 'Il colore dei numeri dell’aspetto Uncharted: bianco, oppure un seppia caldo come inchiostro su pergamena.', 'Uncharted の見た目での数字の色です。白、または羊皮紙のインクのような暖かいセピア。'),
    'White': L(
        'Blanco', 'Branco', 'Blanc', 'Weiß', 'Bianco', '白'),
    'Sepia': L(
        'Sepia', 'Sépia', 'Sépia', 'Sepia', 'Seppia', 'セピア'),
    'Saved as game {}.': L(
        'Guardado como partida {}.', 'Salvo como jogo {}.', 'Sauvegardé comme partie {}.', 'Als Spiel {} gespeichert.', 'Salvato come partita {}.', 'ゲーム {} としてセーブしました。'),
    'A new game from where you are now: your last checkpoint, as the game last saved it. The game you are playing stays the one in play; the new one is a copy you can load later.': L(
        'Una partida nueva desde donde estás ahora: tu último punto de control, tal como el juego lo guardó por última vez. La partida que estás jugando sigue siendo la que se juega; la nueva es una copia que puedes cargar más tarde.', 'Um jogo novo de onde você está agora: seu último checkpoint, como o jogo salvou pela última vez. O jogo que você está jogando continua sendo o jogado; o novo é uma cópia que você pode carregar depois.', 'Une nouvelle partie à partir d’où vous êtes : votre dernier point de contrôle, tel que le jeu l’a sauvegardé en dernier. La partie en cours reste celle que vous jouez ; la nouvelle est une copie que vous pourrez charger plus tard.', 'Ein neues Spiel von dort, wo du gerade bist: dein letzter Kontrollpunkt, wie das Spiel ihn zuletzt gespeichert hat. Das Spiel, das du spielst, bleibt das gespielte; das neue ist eine Kopie, die du später laden kannst.', 'Una nuova partita da dove ti trovi ora: il tuo ultimo checkpoint, come il gioco l’ha salvato l’ultima volta. La partita che stai giocando resta quella in corso; la nuova è una copia che potrai caricare in seguito.', '今いる場所から新しいゲームを作ります。ゲームが最後にセーブしたチェックポイントの内容です。プレイ中のゲームはそのままで、新しいほうは後でロードできるコピーです。'),
    'Not in practice mode: the game is saving to a practice copy. Keep this progress on the Checkpoints page makes a game of it.': L(
        'No en el modo práctica: el juego guarda en una copia de práctica. «Conservar este progreso», en la página Puntos de control, la convierte en una partida.', 'Não no modo de prática: o jogo salva em uma cópia de prática. "Manter este progresso", na página Checkpoints, faz dela um jogo.', 'Pas en mode entraînement : le jeu sauvegarde dans une copie d’entraînement. « Conserver cette progression », sur la page Points de contrôle, en fait une partie.', 'Nicht im Übungsmodus: Das Spiel speichert in eine Übungskopie. „Diesen Fortschritt behalten“ auf der Seite Kontrollpunkte macht daraus ein Spiel.', 'Non in modalità pratica: il gioco salva in una copia di pratica. «Mantieni questi progressi», nella pagina Checkpoint, ne fa una partita.', '練習モード中は使えません。ゲームは練習用コピーにセーブしています。チェックポイントのページの「この進行状況を残す」でゲームにできます。'),
    'Nothing to save yet: the game has not saved.': L(
        'Aún no hay nada que guardar: el juego no ha guardado.', 'Ainda não há o que salvar: o jogo não salvou.', 'Rien à sauvegarder pour l’instant : le jeu n’a pas encore sauvegardé.', 'Noch nichts zu speichern: Das Spiel hat noch nicht gespeichert.', 'Ancora niente da salvare: il gioco non ha salvato.', 'まだセーブするものがありません。ゲームがまだセーブしていません。'),
    'Empty': L('Vacío', 'Vazio', 'Vide', 'Leer', 'Vuoto', '空き'),
    'Only with HDR, which is off in this session.': L(
        'Solo con HDR, que está desactivado en esta sesión.', 'Só com HDR, que está desligado nesta sessão.', 'Seulement avec le HDR, désactivé dans cette session.', 'Nur mit HDR, das in dieser Sitzung aus ist.', 'Solo con l’HDR, che in questa sessione è disattivato.', 'HDR が必要ですが、このセッションではオフです。'),
    'Only with NVIDIA DLSS as the anti-aliasing.': L(
        'Solo con NVIDIA DLSS como suavizado.', 'Só com NVIDIA DLSS como antisserrilhamento.', 'Seulement avec NVIDIA DLSS comme anticrénelage.', 'Nur mit NVIDIA DLSS als Kantenglättung.', 'Solo con NVIDIA DLSS come antialiasing.', 'アンチエイリアスが NVIDIA DLSS のときだけ使えます。'),
    'Only with an anti-aliasing other than Off.': L(
        'Solo con un suavizado distinto de Desactivado.', 'Só com um antisserrilhamento diferente de Desligado.', 'Seulement avec un anticrénelage autre que Désactivé.', 'Nur mit einer anderen Kantenglättung als Aus.', 'Solo con un antialiasing diverso da Disattivato.', 'アンチエイリアスがオフ以外のときだけ使えます。'),
    'Only with frame generation on.': L(
        'Solo con la generación de fotogramas activada.', 'Só com a geração de quadros ligada.', 'Seulement avec la génération d’images activée.', 'Nur mit eingeschalteter Frame Generation.', 'Solo con la generazione di fotogrammi attiva.', 'フレーム生成がオンのときだけ使えます。'),
    "Only with the Drake's journal menu style.": L(
        'Solo con el estilo de menú Diario de Drake.', 'Só com o estilo de menu Diário do Drake.', 'Seulement avec le style de menu Journal de Drake.', 'Nur mit dem Menüstil Drakes Tagebuch.', 'Solo con lo stile di menu Diario di Drake.', 'メニューのスタイルが「ドレイクの手帳」のときだけ使えます。'),
    'Only with the Uncharted look of the performance display.': L(
        'Solo con el aspecto Uncharted del indicador de rendimiento.', 'Só com a aparência Uncharted do indicador de desempenho.', 'Seulement avec l’aspect Uncharted de l’affichage des performances.', 'Nur mit dem Uncharted-Aussehen der Leistungsanzeige.', 'Solo con l’aspetto Uncharted dell’indicatore prestazioni.', 'パフォーマンス表示の見た目が Uncharted のときだけ使えます。'),
    'Only with the Classic look of the performance display.': L(
        'Solo con el aspecto Clásico del indicador de rendimiento.', 'Só com a aparência Clássico do indicador de desempenho.', 'Seulement avec l’aspect Classique de l’affichage des performances.', 'Nur mit dem klassischen Aussehen der Leistungsanzeige.', 'Solo con l’aspetto Classico dell’indicatore prestazioni.', 'パフォーマンス表示の見た目がクラシックのときだけ使えます。'),
    '— needs the FSR 4 files: in the launcher, Display > AMD FSR 4 files > Download FSR 4 files': L(
        '— necesita los archivos de FSR 4: en el lanzador, Pantalla > Archivos de AMD FSR 4 > Descargar archivos de FSR 4', '— precisa dos arquivos do FSR 4: no launcher, Tela > Arquivos do AMD FSR 4 > Baixar arquivos do FSR 4', '— nécessite les fichiers FSR 4 : dans le lanceur, Affichage > Fichiers AMD FSR 4 > Télécharger les fichiers FSR 4', '— braucht die FSR-4-Dateien: im Launcher, Anzeige > AMD-FSR-4-Dateien > FSR-4-Dateien herunterladen', '— servono i file di FSR 4: nel launcher, Schermo > File AMD FSR 4 > Scarica i file di FSR 4', '— FSR 4 のファイルが必要です: ランチャーの「ディスプレイ」>「AMD FSR 4 のファイル」>「FSR 4 のファイルをダウンロード」'),
    '— only with DLSS frame generation': L(
        '— solo con la generación de fotogramas DLSS', '— só com a geração de quadros DLSS', '— seulement avec la génération d’images DLSS', '— nur mit DLSS Frame Generation', '— solo con la generazione di fotogrammi DLSS', '— DLSS フレーム生成のときだけ'),
    'L1 / R1 or Q / E: page    Cross (A) ×2 or double-click: go there    Right: more    Circle (B) or Esc: close': L(
        'L1 / R1 o Q / E: página    Cruz (A) ×2 o doble clic: ir allí    Derecha: más    Círculo (B) o Esc: cerrar', 'L1 / R1 ou Q / E: página    Cruz (A) ×2 ou clique duplo: ir para lá    Direita: mais    Círculo (B) ou Esc: fechar', 'L1 / R1 ou Q / E : page    Croix (A) ×2 ou double-clic : y aller    Droite : plus    Rond (B) ou Échap : fermer', 'L1 / R1 oder Q / E: Seite    Kreuz (A) ×2 oder Doppelklick: dorthin    Rechts: mehr    Kreis (B) oder Esc: schließen', 'L1 / R1 o Q / E: pagina    Croce (A) ×2 o doppio clic: vai lì    Destra: altro    Cerchio (B) o Esc: chiudi', 'L1 / R1 または Q / E: ページ    ×(A) を 2 回またはダブルクリック: そこへ移動    右: その他    ○(B) または Esc: 閉じる'),
    'Text font': L(
        'Fuente del texto', 'Fonte do texto', 'Police du texte', 'Textschrift', 'Carattere del testo',
        'テキストのフォント'),
    "The font of this menu's running text, such as this description. Auto: Source Sans 3 in the Uncharted and Classic menu styles, EB Garamond in Drake's journal. Bundled: DejaVu Sans, the port's plain font. Characters a font does not have (Japanese, and Cyrillic in Crimson Pro) come from the bundled fonts.": L(
        'La fuente del texto corrido de este menú, como esta descripción. Automático: Source Sans 3 en los estilos de menú Uncharted y Clásico, EB Garamond en el Diario de Drake. Incluida: DejaVu Sans, la fuente sencilla del port. Los caracteres que una fuente no tiene (el japonés, y el cirílico en Crimson Pro) salen de las fuentes incluidas.',
        'A fonte do texto corrido deste menu, como esta descrição. Automático: Source Sans 3 nos estilos de menu Uncharted e Clássico, EB Garamond no Diário do Drake. Incluída: DejaVu Sans, a fonte simples do port. Os caracteres que uma fonte não tem (japonês, e cirílico na Crimson Pro) vêm das fontes incluídas.',
        'La police du texte courant de ce menu, comme cette description. Automatique : Source Sans 3 dans les styles de menu Uncharted et Classique, EB Garamond dans le Journal de Drake. Fournie : DejaVu Sans, la police simple du portage. Les caractères qu’une police n’a pas (le japonais, et le cyrillique dans Crimson Pro) viennent des polices fournies.',
        'Die Schrift des Fließtexts in diesem Menü, etwa dieser Beschreibung. Automatisch: Source Sans 3 in den Menüstilen Uncharted und Klassisch, EB Garamond in Drakes Tagebuch. Mitgeliefert: DejaVu Sans, die schlichte Schrift des Ports. Zeichen, die eine Schrift nicht hat (Japanisch, und Kyrillisch in Crimson Pro), kommen aus den mitgelieferten Schriften.',
        'Il carattere del testo corrente di questo menu, come questa descrizione. Automatico: Source Sans 3 negli stili di menu Uncharted e Classico, EB Garamond nel Diario di Drake. Incluso: DejaVu Sans, il carattere semplice del port. I caratteri che un font non ha (il giapponese, e il cirillico in Crimson Pro) vengono dai caratteri inclusi.',
        'このメニューの説明文など、本文のフォントです。自動: メニューのスタイルが Uncharted とクラシックのときは Source Sans 3、ドレイクの手帳のときは EB Garamond。同梱: DejaVu Sans（移植版の標準フォント）。フォントにない文字（日本語、Crimson Pro のキリル文字）は同梱のフォントで表示します。'),
    # (the fonts' own names, the same in every language)
    'Source Sans 3': L(
        'Source Sans 3', 'Source Sans 3', 'Source Sans 3', 'Source Sans 3', 'Source Sans 3', 'Source Sans 3'),
    'Fira Sans': L(
        'Fira Sans', 'Fira Sans', 'Fira Sans', 'Fira Sans', 'Fira Sans', 'Fira Sans'),
    'EB Garamond': L(
        'EB Garamond', 'EB Garamond', 'EB Garamond', 'EB Garamond', 'EB Garamond', 'EB Garamond'),
    'Crimson Pro': L(
        'Crimson Pro', 'Crimson Pro', 'Crimson Pro', 'Crimson Pro', 'Crimson Pro', 'Crimson Pro'),
    'Auto': L(
        'Automático', 'Automático', 'Automatique', 'Automatisch', 'Automatico', '自動'),
    'Bundled': L(
        'Incluida', 'Incluída', 'Fournie', 'Mitgeliefert', 'Incluso', '同梱'),
    'Pause while the menu is open': L(
        'Pausar con el menú abierto', 'Pausar com o menu aberto', 'Pause quand le menu est ouvert',
        'Pausieren, solange das Menü offen ist', 'Pausa con il menu aperto', 'メニューを開いている間は一時停止'),
    'The game stands still while this menu is open, its sound too, and goes on from the same moment when you close it. Changes to the picture show once the game runs again.': L(
        'El juego se detiene mientras este menú está abierto, también su sonido, y continúa desde el mismo momento cuando lo cierras. Los cambios en la imagen se ven cuando el juego vuelve a correr.',
        'O jogo fica parado enquanto este menu está aberto, o som também, e continua do mesmo momento quando você o fecha. As mudanças na imagem aparecem quando o jogo volta a rodar.',
        'Le jeu s’arrête tant que ce menu est ouvert, son son aussi, et reprend au même instant quand tu le fermes. Les changements de l’image se voient quand le jeu tourne à nouveau.',
        'Das Spiel hält an, solange dieses Menü offen ist, auch sein Ton, und läuft beim Schließen vom selben Moment an weiter. Änderungen am Bild sind zu sehen, sobald das Spiel wieder läuft.',
        'Il gioco si ferma mentre questo menu è aperto, anche il suono, e riprende dallo stesso momento quando lo chiudi. Le modifiche all’immagine si vedono quando il gioco riparte.',
        'このメニューを開いている間はゲームが音も含めて止まり、閉じると止まったところから再開します。画面の変更はゲームが再び動き出してから表示されます。'),
    'Menu style': L(
        'Estilo del menú', 'Estilo do menu', 'Style du menu', 'Menüstil', 'Stile del menu', 'メニューのスタイル'),
    "How this menu looks. Uncharted: as the games' own menus, the pages in a list on the left, in the game's own font (read from your game files). Drake's journal: the same on a sheet of paper, in ink. Classic: a dark window with gold accents and the pages as tabs along the top.": L(
        'Cómo se ve este menú. Uncharted: como los menús propios de los juegos, con las páginas en una lista a la izquierda, con la fuente del propio juego (leída de tus archivos del juego). Diario de Drake: lo mismo sobre una hoja de papel, en tinta. Clásico: una ventana oscura con detalles dorados y las páginas como pestañas arriba.', 'A aparência deste menu. Uncharted: como os menus do próprio jogo, com as páginas em uma lista à esquerda, na fonte do próprio jogo (lida dos arquivos do seu jogo). Diário do Drake: o mesmo em uma folha de papel, em tinta. Clássico: uma janela escura com detalhes dourados e as páginas como abas no topo.', 'L’aspect de ce menu. Uncharted : comme les menus des jeux eux-mêmes, avec les pages dans une liste à gauche, dans la police du jeu (lue depuis vos fichiers du jeu). Journal de Drake : la même chose sur une feuille de papier, à l’encre. Classique : une fenêtre sombre aux accents dorés avec les pages en onglets en haut.', 'So sieht dieses Menü aus. Uncharted: wie die eigenen Menüs der Spiele, mit den Seiten in einer Liste links, in der Schrift des Spiels (aus deinen Spieldateien gelesen). Drakes Tagebuch: dasselbe auf einem Blatt Papier, in Tinte. Klassisch: ein dunkles Fenster mit goldenen Akzenten und den Seiten als Reitern oben.', 'L’aspetto di questo menu. Uncharted: come i menu dei giochi stessi, con le pagine in un elenco a sinistra, nel carattere del gioco (letto dai file del tuo gioco). Diario di Drake: lo stesso su un foglio di carta, a inchiostro. Classico: una finestra scura con dettagli dorati e le pagine come schede in alto.', 'このメニューの見た目です。Uncharted: ゲーム本来のメニューのように、ページを左のリストに並べ、ゲーム自身のフォント（ゲームファイルから読み込み）で表示します。ドレイクの手帳: 同じものを紙の上にインクで書いた見た目です。クラシック: 金色のアクセントのある暗いウィンドウで、ページを上部のタブにします。'),
    'Menu sounds': L(
        'Sonidos del menú', 'Sons do menu', 'Sons du menu', 'Menütöne', 'Suoni del menu', 'メニューの効果音'),
    "The games' own menu sounds in this menu, read from your game files: how loud they are; 0% turns them off.": L(
        'Los sonidos de menú de los propios juegos en este menú, leídos de tus archivos del juego: su volumen; 0% los desactiva.',
        'Os sons de menu dos próprios jogos neste menu, lidos dos arquivos do seu jogo: o volume deles; 0% os desativa.',
        'Les sons de menu des jeux eux-mêmes dans ce menu, lus depuis vos fichiers du jeu : leur volume ; 0 % les désactive.',
        'Die eigenen Menütöne der Spiele in diesem Menü, aus deinen Spieldateien gelesen: ihre Lautstärke; 0% schaltet sie aus.',
        'I suoni dei menu dei giochi stessi in questo menu, letti dai file del tuo gioco: il loro volume; 0% li disattiva.',
        'このメニューで鳴らす、ゲーム本来のメニュー効果音（ゲームファイルから読み込み）の音量です。0% でオフになります。'),
    'Menu size': L(
        'Tamaño del menú', 'Tamanho do menu', 'Taille du menu', 'Menügröße', 'Dimensione del menu', 'メニューの大きさ'),
    'The size of this menu and of the performance display, in percent of their normal size (which follows the height of the picture).': L(
        'El tamaño de este menú y del indicador de rendimiento, en porcentaje de su tamaño normal (que sigue la altura de la imagen).', 'O tamanho deste menu e do indicador de desempenho, em porcentagem do tamanho normal (que acompanha a altura da imagem).', 'La taille de ce menu et de l’affichage des performances, en pourcentage de leur taille normale (qui suit la hauteur de l’image).', 'Die Größe dieses Menüs und der Leistungsanzeige in Prozent ihrer normalen Größe (die der Bildhöhe folgt).', 'La dimensione di questo menu e dell’indicatore delle prestazioni, in percentuale della loro dimensione normale (che segue l’altezza dell’immagine).', 'このメニューとパフォーマンス表示の大きさを、通常の大きさ（映像の高さに連動）に対する割合（％）で指定します。'),
    'Quality': L(
        'Calidad', 'Qualidade', 'Qualité', 'Qualität', 'Qualità', 'クオリティ'),
    'Full resolution textures': L(
        'Texturas a resolución completa', 'Texturas em resolução total', 'Textures en pleine résolution', 'Texturen in voller Auflösung', 'Texture a piena risoluzione', 'フル解像度テクスチャ'),
    'Uncharted 2 and 3: every texture at its full size from the start, as the developers’ debug switch does, instead of the smaller versions the games stream in first: trees, leaves and far buildings stay sharp. Uses more video memory; about 1% slower.': L(
        'Uncharted 2 y 3: todas las texturas a su tamaño completo desde el principio, como hace el interruptor de depuración de los desarrolladores, en vez de las versiones más pequeñas que los juegos cargan primero: árboles, hojas y edificios lejanos se mantienen nítidos. Usa más memoria de vídeo; un 1% más lento aproximadamente.', 'Uncharted 2 e 3: todas as texturas no tamanho total desde o início, como faz a chave de depuração dos desenvolvedores, em vez das versões menores que os jogos carregam primeiro: árvores, folhas e prédios distantes ficam nítidos. Usa mais memória de vídeo; cerca de 1% mais lento.', 'Uncharted 2 et 3 : toutes les textures à leur taille maximale dès le départ, comme le fait l’option de débogage des développeurs, au lieu des versions plus petites que les jeux chargent d’abord : arbres, feuillages et bâtiments lointains restent nets. Utilise plus de mémoire vidéo ; environ 1 % plus lent.', 'Uncharted 2 und 3: jede Textur von Anfang an in voller Größe, wie es der Debug-Schalter der Entwickler tut, statt der kleineren Versionen, die die Spiele zuerst nachladen: Bäume, Blätter und ferne Gebäude bleiben scharf. Braucht mehr Videospeicher; etwa 1 % langsamer.', 'Uncharted 2 e 3: ogni texture a dimensione piena fin dall’inizio, come fa l’interruttore di debug degli sviluppatori, invece delle versioni più piccole che i giochi caricano per prime: alberi, foglie ed edifici lontani restano nitidi. Usa più memoria video; circa l’1% più lento.', 'Uncharted 2 と 3: 開発者のデバッグスイッチと同じく、最初から全テクスチャを最大サイズで読み込みます（通常はゲームが先に小さい版を読み込みます）。木、葉、遠くの建物もくっきり保たれます。ビデオメモリを多く使い、約1％遅くなります。'),
    'Hi-res lamp and flashlight shadows': L(
        'Sombras de alta resolución de lámparas y linterna', 'Sombras em alta resolução de lâmpadas e lanterna', 'Ombres haute résolution des lampes et de la lampe torche', 'Hochauflösende Schatten von Lampen und Taschenlampe', 'Ombre ad alta risoluzione di lampade e torcia', '高解像度のランプとライトの影'),
    'Uncharted 2 and 3: a bigger shadow map for lamps and the flashlight, sharper shadow edges (the developers’ debug switch).': L(
        'Uncharted 2 y 3: un mapa de sombras más grande para lámparas y la linterna, bordes de sombra más nítidos (el interruptor de depuración de los desarrolladores).', 'Uncharted 2 e 3: um mapa de sombras maior para lâmpadas e lanterna, bordas de sombra mais nítidas (a chave de depuração dos desenvolvedores).', 'Uncharted 2 et 3 : une carte d’ombres plus grande pour les lampes et la lampe torche, des bords d’ombre plus nets (l’option de débogage des développeurs).', 'Uncharted 2 und 3: eine größere Shadow-Map für Lampen und die Taschenlampe, schärfere Schattenkanten (der Debug-Schalter der Entwickler).', 'Uncharted 2 e 3: una shadow map più grande per lampade e torcia, bordi delle ombre più nitidi (l’interruttore di debug degli sviluppatori).', 'Uncharted 2 と 3: ランプとライトの影のシャドウマップを大きくし、影の輪郭をくっきりさせます（開発者のデバッグスイッチ）。'),
    'Final picture': L(
        'Imagen final', 'Imagem final', 'Image finale', 'Endbild', 'Immagine finale', '最終映像'),
    "How the brighter highlights of the games' own scenes (see HDR above) are made. SDR + highlights: the game's SDR picture as it is; only what is brighter than a knee gets the scene's own brightness. Game curve extended: the game's own film curve up to its turning point, then straight on into HDR. RenoDX tone mapping: the RenoDX tone mapper with its own picture settings.": L(
        'Cómo se generan los brillos más intensos de las escenas propias de los juegos (ver HDR arriba). SDR + luces altas: la imagen SDR del juego tal cual; solo lo que supera un umbral recibe el brillo propio de la escena. Curva del juego extendida: la curva fílmica propia del juego hasta su punto de inflexión y luego recta hacia el HDR. Mapeo de tonos RenoDX: el mapeador de tonos de RenoDX con sus propios ajustes de imagen.', 'Como são feitos os realces mais brilhantes das cenas próprias dos jogos (veja HDR acima). SDR + realces: a imagem SDR do jogo como está; só o que passa de um limiar recebe o brilho próprio da cena. Curva do jogo estendida: a curva fílmica do próprio jogo até o ponto de inflexão e depois reta rumo ao HDR. Mapeamento de tons RenoDX: o mapeador de tons do RenoDX com seus próprios ajustes de imagem.', 'Comment sont produites les hautes lumières les plus brillantes des scènes propres aux jeux (voir HDR ci-dessus). SDR + hautes lumières : l’image SDR du jeu telle quelle ; seul ce qui dépasse un seuil reçoit la luminosité propre à la scène. Courbe du jeu prolongée : la courbe filmique propre au jeu jusqu’à son point d’inflexion, puis tout droit vers le HDR. Mappage tonal RenoDX : le mappeur tonal de RenoDX avec ses propres réglages d’image.', 'Wie die helleren Spitzlichter der eigenen Szenen der Spiele (siehe HDR oben) entstehen. SDR + Spitzlichter: das SDR-Bild des Spiels unverändert; nur was über einem Knick liegt, bekommt die eigene Helligkeit der Szene. Spielkurve verlängert: die eigene Filmkurve des Spiels bis zu ihrem Wendepunkt, dann geradeaus weiter ins HDR. RenoDX-Tone-Mapping: der RenoDX-Tone-Mapper mit eigenen Bildeinstellungen.', 'Come vengono prodotte le alte luci più brillanti delle scene proprie dei giochi (vedi HDR sopra). SDR + alte luci: l’immagine SDR del gioco così com’è; solo ciò che supera una soglia riceve la luminosità propria della scena. Curva del gioco estesa: la curva filmica propria del gioco fino al suo punto di flesso, poi dritta verso l’HDR. Mappatura dei toni RenoDX: il mappatore dei toni di RenoDX con le sue impostazioni dell’immagine.', 'ゲーム本来のシーンのより明るいハイライトの作り方です（上の HDR を参照）。SDR + ハイライト: ゲームの SDR 映像をそのまま使い、しきい値を超える部分だけシーン本来の明るさにします。ゲームのカーブを延長: ゲーム本来のフィルムカーブを変曲点まで使い、その先は HDR へまっすぐ延ばします。RenoDX トーンマッピング: 独自の映像設定を持つ RenoDX のトーンマッパーを使います。'),
    'Menu brightness (nits)': L(
        'Brillo del menú (nits)', 'Brilho do menu (nits)', 'Luminosité du menu (nits)', 'Menühelligkeit (Nits)', 'Luminosità del menu (nits)', 'メニューの明るさ (nits)'),
    'The brightness of white in this menu, the performance display and the port’s other pages and notices, apart from the game’s paper white. Lower it if the menu glares in a dark room.': L(
        'El brillo del blanco en este menú, el indicador de rendimiento y las demás páginas y avisos del port, aparte del blanco de papel del juego. Bájalo si el menú deslumbra en una habitación oscura.', 'O brilho do branco neste menu, no indicador de desempenho e nas demais páginas e avisos do port, à parte o branco de papel do jogo. Reduza se o menu ofuscar em um quarto escuro.', 'La luminosité du blanc dans ce menu, l’affichage des performances et les autres pages et messages du portage, à part le blanc papier du jeu. Baissez-la si le menu éblouit dans une pièce sombre.', 'Die Helligkeit von Weiß in diesem Menü, in der Leistungsanzeige und in den anderen Seiten und Hinweisen des Ports, unabhängig vom Papierweiß des Spiels. Verringere sie, wenn das Menü in einem dunklen Raum blendet.', 'La luminosità del bianco in questo menu, nell’indicatore delle prestazioni e nelle altre pagine e avvisi del port, a parte il bianco carta del gioco. Abbassala se il menu abbaglia in una stanza buia.', 'このメニュー、パフォーマンス表示、ポートのその他のページや通知での白の明るさです（ゲームのペーパーホワイトとは別）。暗い部屋でメニューがまぶしいときは下げてください。'),
    "The language of the launcher and of this menu. The game's own language is Language above.": L(
        'El idioma del launcher y de este menú. El idioma propio del juego es Idioma, arriba.', 'O idioma do launcher e deste menu. O idioma do próprio jogo é Idioma, acima.', 'La langue du launcher et de ce menu. La langue du jeu lui-même est Langue, ci-dessus.', 'Die Sprache des Launchers und dieses Menüs. Die Sprache des Spiels selbst ist Sprache oben.', 'La lingua del launcher e di questo menu. La lingua del gioco stesso è Lingua, sopra.', 'ランチャーとこのメニューの言語です。ゲーム自体の言語は上の「言語」です。'),
    'Start': L(
        'Inicio', 'Início', 'Démarrage', 'Start', 'Avvio', '起動'),
    'Unlocks': L(
        'Desbloqueos', 'Desbloqueios', 'Déblocages', 'Freischaltungen', 'Sblocchi', '解放要素'),
    'Xbox button style': L(
        'Estilo de los botones de Xbox', 'Estilo dos botões do Xbox', 'Style des boutons Xbox', 'Stil der Xbox-Tasten', 'Stile dei pulsanti Xbox', 'Xbox ボタンのスタイル'),
    "How the Xbox buttons look: hand-drawn pictures with coloured halos, or dark buttons with coloured letters and a softer glow. Takes effect at the next start.": L(
        'Cómo se ven los botones de Xbox: las imágenes dibujadas a mano con halos de colores, o los botones oscuros con letras de colores y un brillo más suave. Se aplica en el próximo inicio.', 'A aparência dos botões do Xbox: as imagens desenhadas à mão com halos coloridos, ou os botões escuros com letras coloridas e um brilho mais suave. Vale a partir da próxima inicialização.', 'L’aspect des boutons Xbox : les images dessinées à la main avec des halos colorés, ou les boutons sombres avec des lettres colorées et une lueur plus douce. Pris en compte au prochain démarrage.', 'Wie die Xbox-Tasten aussehen: die handgezeichneten Bilder mit farbigen Lichthöfen oder die dunklen Tasten mit farbigen Buchstaben und weicherem Glühen. Gilt ab dem nächsten Start.', 'L’aspetto dei pulsanti Xbox: le immagini disegnate a mano con aloni colorati, oppure i pulsanti scuri con lettere colorate e un bagliore più morbido. Ha effetto al prossimo avvio.', 'Xbox ボタンの見た目です。手描き画像（色付きの光彩）か、ダークなボタン（色付きの文字とやわらかい光）から選びます。次回の起動から反映されます。'),
    'Each cheat only affects its own game. In the game it switches at once, while you play.': L(
        'Cada truco solo afecta a su propio juego. En el juego se activa al instante, mientras juegas.', 'Cada trapaça afeta apenas o próprio jogo. No jogo, ela muda na hora, enquanto você joga.', 'Chaque triche n’affecte que son propre jeu. Dans le jeu, elle s’active tout de suite, pendant que vous jouez.', 'Jeder Cheat wirkt nur auf sein eigenes Spiel. Im Spiel schaltet er sofort um, während du spielst.', 'Ogni trucco riguarda solo il proprio gioco. Nel gioco scatta subito, mentre giochi.', '各チートは対応するゲームにのみ影響します。ゲーム中は、プレイしながらすぐに切り替わります。'),
    'Developer mode only affects its own game; it is set when the game starts.': L(
        'El modo desarrollador solo afecta a su propio juego; se fija al iniciar el juego.', 'O modo desenvolvedor afeta apenas o próprio jogo; ele é definido quando o jogo inicia.', 'Le mode développeur n’affecte que son propre jeu ; il est défini au démarrage du jeu.', 'Der Entwicklermodus wirkt nur auf sein eigenes Spiel; er wird beim Start des Spiels festgelegt.', 'La modalità sviluppatore riguarda solo il proprio gioco; viene impostata all’avvio del gioco.', '開発者モードは対応するゲームにのみ影響し、ゲームの起動時に設定されます。'),
    'The text of developer mode, shown or hidden while you play.': L(
        'El texto del modo desarrollador, mostrado u oculto mientras juegas.', 'O texto do modo desenvolvedor, mostrado ou oculto enquanto você joga.', 'Le texte du mode développeur, affiché ou masqué pendant que vous jouez.', 'Der Text des Entwicklermodus, während des Spielens ein- oder ausgeblendet.', 'Il testo della modalità sviluppatore, mostrato o nascosto mentre giochi.', '開発者モードの文字表示を、プレイ中に表示／非表示にします。'),
    "Each game's shaders are built once for your graphics card, so play does not stutter when it meets a new one. In the background the game starts at once but stutters until it is done.": L(
        'Los shaders de cada juego se crean una vez para tu tarjeta gráfica, así que el juego no se entrecorta al encontrar uno nuevo. En segundo plano el juego arranca enseguida, pero se entrecorta hasta que termina.', 'Os shaders de cada jogo são criados uma vez para a sua placa de vídeo, então o jogo não engasga ao encontrar um novo. Em segundo plano o jogo inicia na hora, mas engasga até terminar.', 'Les shaders de chaque jeu sont construits une fois pour votre carte graphique, pour que le jeu ne saccade pas en en rencontrant un nouveau. En arrière-plan, le jeu démarre tout de suite mais saccade jusqu’à la fin.', 'Die Shader jedes Spiels werden einmal für deine Grafikkarte erstellt, damit das Spiel nicht ruckelt, wenn es einen neuen braucht. Im Hintergrund startet das Spiel sofort, ruckelt aber, bis alles fertig ist.', 'Gli shader di ogni gioco vengono creati una volta per la tua scheda video, così il gioco non scatta quando ne incontra uno nuovo. In background il gioco parte subito ma scatta finché non ha finito.', '各ゲームのシェーダーはお使いのグラフィックスカード向けに一度だけ作成されるため、新しいシェーダーに出会ってもカクつきません。バックグラウンドの場合はすぐ起動しますが、完了するまでカクつきます。'),
    'How many CPU cores the shader preparation uses before playing.': L(
        'Cuántos núcleos de CPU usa la preparación de shaders antes de jugar.', 'Quantos núcleos de CPU a preparação de shaders usa antes de jogar.', 'Combien de cœurs de processeur la préparation des shaders utilise avant de jouer.', 'Wie viele CPU-Kerne die Shader-Vorbereitung vor dem Spielen nutzt.', 'Quanti core della CPU usa la preparazione degli shader prima di giocare.', 'プレイ前のシェーダー準備が使う CPU コアの数です。'),
    'native': L(
        'nativo', 'nativo', 'natif', 'nativ', 'nativo', 'ネイティブ'),
    'supersampled': L(
        'supermuestreo', 'supersampling', 'suréchantillonné', 'Supersampling', 'supersampling', 'スーパーサンプリング'),
    'max %.1f ms': L(
        'máx. %.1f ms', 'máx. %.1f ms', 'max %.1f ms', 'max. %.1f ms', 'max %.1f ms', '最大 %.1f ms'),
    'of %.1f GB': L(
        'de %.1f GB', 'de %.1f GB', 'sur %.1f Go', 'von %.1f GB', 'di %.1f GB', '/ %.1f GB'),
    'game %.1f GB': L(
        'juego %.1f GB', 'jogo %.1f GB', 'jeu %.1f Go', 'Spiel %.1f GB', 'gioco %.1f GB', 'ゲーム %.1f GB'),
    'game %.0f %%': L(
        'juego %.0f %%', 'jogo %.0f %%', 'jeu %.0f %%', 'Spiel %.0f %%', 'gioco %.0f %%', 'ゲーム %.0f %%'),
    'ENGINE': L(
        'MOTOR', 'MOTOR', 'MOTEUR', 'ENGINE', 'MOTORE', 'エンジン'),
    'GPU work per frame': L(
        'Trabajo de la GPU por cuadro', 'Trabalho da GPU por quadro', 'Travail du GPU par image', 'GPU-Arbeit pro Bild', 'Lavoro della GPU per fotogramma', '1フレームあたりの GPU 処理'),
    '%.2f ms  ·  busy %.0f %%': L(
        '%.2f ms  ·  ocupada %.0f %%', '%.2f ms  ·  ocupada %.0f %%', '%.2f ms  ·  occupé %.0f %%', '%.2f ms  ·  ausgelastet %.0f %%', '%.2f ms  ·  occupata %.0f %%', '%.2f ms  ·  使用率 %.0f %%'),
    'GPU feed busy': L(
        'Alimentación de GPU ocupada', 'Alimentação da GPU ocupada', 'Alimentation du GPU occupée', 'GPU-Zufuhr ausgelastet', 'Alimentazione GPU occupata', 'GPU への投入の使用率'),
    'Shaders built while playing': L(
        'Shaders creados al jugar', 'Shaders criados durante o jogo', 'Shaders construits en jouant', 'Beim Spielen erstellte Shader', 'Shader creati durante il gioco', 'プレイ中に作成したシェーダー'),
    'Shaders built in the background': L(
        'Shaders creados en segundo plano', 'Shaders criados em segundo plano', 'Shaders construits en arrière-plan', 'Im Hintergrund erstellte Shader', 'Shader creati in background', 'バックグラウンドで作成したシェーダー'),
    'Waiting for shaders': L(
        'Esperando shaders', 'Aguardando shaders', 'Attente des shaders', 'Warten auf Shader', 'In attesa degli shader', 'シェーダー待ち'),
    'Frame limit wait': L(
        'Espera del límite de cuadros', 'Espera do limite de quadros', 'Attente de la limite d’images', 'Wartezeit der Bildratenbegrenzung', 'Attesa del limite di fotogrammi', 'フレーム上限による待機'),
    'PICTURE': L(
        'IMAGEN', 'IMAGEM', 'IMAGE', 'BILD', 'IMMAGINE', '映像'),
    'Render size': L(
        'Tamaño de renderizado', 'Tamanho de renderização', 'Taille de rendu', 'Renderauflösung', 'Dimensione di rendering', 'レンダリングサイズ'),
    'Output size': L(
        'Tamaño de salida', 'Tamanho de saída', 'Taille de sortie', 'Ausgabegröße', 'Dimensione di uscita', '出力サイズ'),
    'off': L(
        'desactivado', 'desligado', 'désactivé', 'aus', 'disattivo', 'オフ'),
    'on': L(
        'activado', 'ligado', 'activé', 'an', 'attivo', 'オン'),
    '%s %dx  ·  %.0f shown': L(
        '%s %dx  ·  %.0f mostrados', '%s %dx  ·  %.0f exibidos', '%s %dx  ·  %.0f affichées', '%s %dx  ·  %.0f angezeigt', '%s %dx  ·  %.0f mostrati', '%s %dx  ·  表示 %.0f'),
    '%s %dx  ·  idle': L(
        '%s %dx  ·  inactiva', '%s %dx  ·  inativa', '%s %dx  ·  inactive', '%s %dx  ·  inaktiv', '%s %dx  ·  inattiva', '%s %dx  ·  待機中'),
}


# ---- Russian (the seventh language) --------------------------------------------------------------------------
# English text -> Russian, only for the texts the launcher does not translate identically (tools/make_overlay_i18n.py
# takes every other Russian text from the launcher's own table, launcher/uncharted_i18n*.py). An entry here wins.
# Terminology follows the launcher: лаунчер, шейдеры, контрольная точка, «Продолжить»; formal "вы".
RUSSIAN = {
    'Options': 'Options',
    'The game was not started from the launcher (no input.ini): changes are not saved.': 'Игра запущена не из лаунчера (нет input.ini): изменения не сохраняются.',
    'Could not write input.ini.': 'Не удалось записать input.ini.',
    'binding removed': 'назначение удалено',
    'Cancelled.': 'Отменено.',
    "Keyboard and mouse: the same settings as the launcher's Controls page, saved in input.ini. Changes work at once; the launcher takes them over the next time it starts.": 'Клавиатура и мышь: те же настройки, что на странице «Управление» в лаунчере, они сохраняются в input.ini. Изменения действуют сразу; лаунчер подхватит их при следующем запуске.',
    'The cursor stays in the game window; hold Left Alt (or switch windows) to free it.': 'Курсор остаётся в окне игры; удерживайте левый Alt (или переключите окно), чтобы освободить его.',
    'Click a box, then press a key or a mouse button (the wheel counts too); Esc cancels. x removes a binding. Each action can have two.': 'Щёлкните по полю, затем нажмите клавишу или кнопку мыши (колесо тоже подходит); Esc отменяет. x удаляет назначение. На каждое действие можно назначить два.',
    "The controller's buttons, vibration and the button pictures: in the launcher's Controls page.": 'Кнопки контроллера, вибрация и значки кнопок: на странице «Управление» в лаунчере.',
    'Uncharted — settings  (Insert / L3+R3)': 'Uncharted — настройки  (Insert / L3+R3)',
    '%.0f FPS  (%.1f ms)   1%% low %.0f': '%.0f FPS  (%.1f мс)   1%% мин. %.0f',
    "Changes here apply at once, for this session. The launcher's settings apply each time the game starts: set the same there to keep a change.": 'Изменения здесь действуют сразу, только в этом сеансе. Настройки лаунчера применяются при каждом запуске игры: чтобы сохранить изменение, задайте то же самое и там.',
    'Settings': 'Настройки',
    'Picture': 'Картинка',
    'Rendering %s': 'Рендеринг %s',
    "(the game's own)": '(как в игре)',
    '(native)': '(родное)',
    '(Quality)': '(Качество)',
    '(Balanced)': '(Баланс)',
    '(Performance)': '(Производительность)',
    'Set in the launcher (Display: Render resolution); it applies when the game starts. Quality, Balanced and Performance render smaller and let the anti-aliasing (DLSS or FSR) rebuild the full size: Uncharted 3 only.': 'Задаётся в лаунчере (Экран: разрешение рендеринга) и применяется при запуске игры. Режимы «Качество», «Баланс» и «Производительность» рисуют картинку меньшего размера, а сглаживание (DLSS или FSR) восстанавливает полный размер: только Uncharted 3.',
    '— not supported by this graphics card': '— не поддерживается этой видеокартой',
    '— after restarting the game': '— после перезапуска игры',
    '%s: applies after restarting the game': '%s: применится после перезапуска игры',
    "It takes the picture at another point of the frame (before or after the game's effects) than the anti-aliasing this session started with; the game is set up for that when it starts.": 'Снимок берётся в другой точке кадра (до или после эффектов игры), чем при сглаживании, с которым начался этот сеанс; игра настраивается под это при запуске.',
    'FSR 4 unavailable: %s': 'FSR 4 недоступен: %s',
    'The mode selected above is active. FSR 4 can be selected again.': 'Выбранный выше режим активен. FSR 4 можно выбрать снова.',
    'GPU does not support the selected FSR 4 shaders; using FSR 3.1': 'Видеокарта не поддерживает выбранные шейдеры FSR 4; используется FSR 3.1',
    'DLSS Frame Generation needs a GeForce RTX 40 or newer': 'Генерации кадров DLSS нужна GeForce RTX 40 или новее',
    'Smooths edges and keeps the picture stable from frame to frame; with an upscaled render resolution it also rebuilds the full size. DLSS needs a GeForce RTX card.': 'Сглаживает края и делает картинку стабильной от кадра к кадру; при уменьшенном разрешении рендеринга ещё и восстанавливает полный размер. Для DLSS нужна видеокарта GeForce RTX.',
    'Sharpness': 'Резкость',
    "Sharpens the anti-aliased picture (AMD RCAS, also with DLSS). 0 is off; the launcher's Low, Medium and High are 0.2, 0.4 and 0.7. Ctrl+click to type a value.": 'Повышает резкость сглаженной картинки (AMD RCAS, в том числе с DLSS). 0 — выкл.; «Низкая», «Средняя» и «Высокая» в лаунчере — это 0,2, 0,4 и 0,7. Ctrl+щелчок — ввести значение.',
    'FSR 3 (any graphics card)': 'FSR 3 (любая видеокарта)',
    "Generated frames between the game's own: 60 FPS on screen becomes 120. Adds a little input latency; menus and cutscene videos are not generated. The launcher's Frame rate limit counts generated frames.": 'Сгенерированные кадры между кадрами самой игры: 60 FPS на экране превращаются в 120. Немного увеличивает задержку ввода; меню и видеоролики не генерируются. Ограничение частоты кадров в лаунчере учитывает сгенерированные кадры.',
    'Aiming: times the mouse sensitivity while aiming (1.00 the same as looking around). Vertical: times it for up and down. Ctrl+click to type a value.': 'Прицеливание: во сколько раз меняется чувствительность мыши при прицеливании (1,00 — как при обычном осмотре). По вертикали: то же для движения вверх и вниз. Ctrl+щелчок — ввести значение.',
    'Other': 'Прочее',
    'FPS counter in the corner': 'Счётчик FPS в углу',
    'Frame time graph': 'График времени кадра',
    'Full performance panel': 'Полная панель производительности',
    'Corner': 'Угол',
    'Top left': 'Слева вверху',
    'Top right': 'Справа вверху',
    'Bottom left': 'Слева внизу',
    'Bottom right': 'Справа внизу',
    "The counter: the game's own frames (FPS and frame time); below, the anti-aliasing, the render size (Q, B, P: Quality, Balanced, Performance) and with frame generation FG, the frames on screen. The full panel adds the 1% and 0.1% lows, a graph of the game's frame times (a spike is a hitch), the processor, memory and graphics card, and the engine's own timings.": 'Счётчик: собственные кадры игры (FPS и время кадра); ниже — сглаживание, размер рендеринга (Q, B, P: «Качество», «Баланс», «Производительность») и при генерации кадров FG — кадры на экране. Полная панель добавляет 1% и 0,1% худших кадров, график времени кадров игры (всплеск — это подтормаживание), процессор, память и видеокарту, а также собственные тайминги движка.',
    'Developer options': 'Параметры разработчика',
    'Sub-pixel jitter': 'Субпиксельное дрожание',
    'Each frame the scene shifts by a fraction of a pixel and the anti-aliasing gathers detail from several frames. Off: smoothing from the history only.': 'В каждом кадре сцена смещается на долю пикселя, и сглаживание собирает детали из нескольких кадров. Выкл.: сглаживание только по истории.',
    'Sharpening pass': 'Проход повышения резкости',
    'FSR 4: auto exposure': 'FSR 4: автоэкспозиция',
    'FSR 4: inverted jitter sign': 'FSR 4: обратный знак дрожания',
    'Reactive mask': 'Маска реактивности',
    'Marks transparent effects (particles, haze) so the upscaler relies less on past frames: fewer trails behind effects, more shimmer under them.': 'Отмечает прозрачные эффекты (частицы, дымку), чтобы апскейлер меньше опирался на прошлые кадры: меньше шлейфов за эффектами, но больше мерцания под ними.',
    'Mask scale': 'Масштаб маски',
    'Mask threshold': 'Порог маски',
    'Mask maximum': 'Максимум маски',
    'Show the mask': 'Показать маску',
    'Exact vectors for animated objects (applies after restarting the game).': 'Точные векторы для анимированных объектов (применится после перезапуска игры).',
    'Show the motion vectors': 'Показать векторы движения',
    'Red/green: horizontal/vertical motion (8 pixels = full brightness); blue: an exact object vector.': 'Красный/зелёный: горизонтальное/вертикальное движение (8 пикселей — полная яркость); синий: точный вектор объекта.',
    'Changes apply after restarting the game': 'Изменения применятся после перезапуска игры',
    'Apply and restart the game': 'Применить и перезапустить игру',
    'Checkpoints': 'Контрольные точки',
    'Save slots': 'Слоты сохранений',
    'Yes': 'Да',
    'Done.': 'Готово.',
    'This checkpoint is not in this release of the game.': 'Этой контрольной точки нет в данной версии игры.',
    'Checkpoint jumps do not work with this release of the game.': 'Переходы к контрольным точкам не работают в этой версии игры.',
    'Checkpoint jumps are not available for this release of the game.': 'Переходы к контрольным точкам недоступны в этой версии игры.',
    'Now: %s': 'Сейчас: %s',
    'Practice mode: the game saves to a practice copy until you restart it. Your own games are not touched.': 'Режим тренировки: до перезапуска игра сохраняется в копию для тренировки. Ваши собственные игры не затрагиваются.',
    'Keep this progress': 'Сохранить этот прогресс',
    'To carry on from here for real (for example past a place that does not work): the practice save becomes a new game of its own, next to your other games, and the game restarts with Continue there. Your other games stay as they are.': 'Чтобы продолжить отсюда по-настоящему (например, пройти место, где что-то не работает): сохранение тренировки станет отдельной новой игрой рядом с вашими остальными, и игра перезапустится с «Продолжить» с этого места. Остальные ваши игры не изменятся.',
    'Keep the practice save as a new game? The game restarts and Continue starts there. Your other games stay as they are.': 'Сохранить сохранение тренировки как новую игру? Игра перезапустится, и «Продолжить» начнётся отсюда. Остальные ваши игры не изменятся.',
    'Yes, keep it': 'Да, сохранить',
    'Jumping turns on practice mode: until the game restarts, it saves to a practice copy, not to your own save.': 'Переход включает режим тренировки: до перезапуска игры она сохраняется в копию для тренировки, а не в ваше сохранение.',
    'Chapter': 'Глава',
    '(now)': '(сейчас)',
    'Go there': 'Перейти',
    'Or double-click a checkpoint in the list, or press A (Cross) twice on it.': 'Или дважды щёлкните контрольную точку в списке, или дважды нажмите на ней A (Крест).',
    'Story save': 'Сюжетное сохранение',
    "Starts with the game's next save.": 'Начинается со следующего сохранения игры.',
    'Your save has moved away from your story (Chapter Select or a new game). The story save stays here until you load it, or make the current save your story save to keep the change.': 'Ваше сохранение ушло от вашего сюжета (выбор главы или новая игра). Сюжетное сохранение остаётся здесь, пока вы его не загрузите или не сделаете текущее сохранение сюжетным, чтобы сохранить изменение.',
    'Follows your playthrough as you play on.': 'Следует за вашим прохождением по мере игры.',
    'Load story save': 'Загрузить сюжетное сохранение',
    'Make this my story save': 'Сделать сюжетным сохранением',
    'Use this after skipping ahead on purpose: the story save then follows your playthrough from where you are now.': 'Используйте после намеренного пропуска вперёд: тогда сюжетное сохранение будет следовать за вашим прохождением с того места, где вы сейчас.',
    'Slots': 'Слоты',
    'Save here': 'Сохранить сюда',
    'Load': 'Загрузить',
    'empty': 'пусто',
    'Before the last load: %s%s': 'Перед последней загрузкой: %s%s',
    'Replace what slot {} holds with your current save?': 'Заменить содержимое слота {} вашим текущим сохранением?',
    'Load the story save? The game restarts and Continue starts there. Your current save is kept as "Before the last load".': 'Загрузить сюжетное сохранение? Игра перезапустится, и «Продолжить» начнётся отсюда. Ваше текущее сохранение останется как «Перед последней загрузкой».',
    'Load the save from before the last load? The game restarts and Continue starts there. Your current save is kept as "Before the last load".': 'Загрузить сохранение, которое было перед последней загрузкой? Игра перезапустится, и «Продолжить» начнётся отсюда. Ваше текущее сохранение останется как «Перед последней загрузкой».',
    'Load slot {}? The game restarts and Continue starts there. Your current save is kept as "Before the last load".': 'Загрузить слот {}? Игра перезапустится, и «Продолжить» начнётся отсюда. Ваше текущее сохранение останется как «Перед последней загрузкой».',
    'Make your current save the story save?': 'Сделать текущее сохранение сюжетным?',
    "Copies of this game's campaign save (the one Continue loads). Treasures, unlocks and trophies are not changed.": 'Копии сохранения кампании этой игры (того, что загружает «Продолжить»). Сокровища, награды и трофеи не меняются.',
    'Save slots are only for Uncharted 1, 2 and 3.': 'Слоты сохранений есть только в Uncharted 1, 2 и 3.',
    'The game is saving: try again in a moment.': 'Игра сохраняется: повторите попытку через мгновение.',
    'There is no campaign save yet.': 'Сохранения кампании пока нет.',
    'Could not copy the save: {}': 'Не удалось скопировать сохранение: {}',
    'Saved in slot {}.': 'Сохранено в слот {}.',
    'Saved.': 'Сохранено.',
    'This is now your story save.': 'Теперь это ваше сюжетное сохранение.',
    'That slot is empty.': 'Этот слот пуст.',
    'Could not write the load request.': 'Не удалось записать запрос на загрузку.',
    'Practice mode is only for Uncharted 1, 2 and 3.': 'Режим тренировки есть только в Uncharted 1, 2 и 3.',
    'Could not start practice mode: {}': 'Не удалось запустить режим тренировки: {}',
    'Going to {}...': 'Переход: {}...',
    'Nothing to save yet: the game has not saved since the jump.': 'Пока нечего сохранять: после перехода игра ещё не сохранялась.',
    'Nothing to keep yet: the game has not saved since the jump.': 'Пока нечего оставлять: после перехода игра ещё не сохранялась.',
    'Could not write the request.': 'Не удалось записать запрос.',
    'an unknown checkpoint': 'неизвестная контрольная точка',
    'no save yet': 'сохранения пока нет',
    'Checkpoint {}': 'Контрольная точка {}',
    'Cutscene': 'Видеоролик',
    'Chapter {}': 'Глава {}',
    'Keyboard: type, Backspace to erase, Enter = OK, Esc = cancel': 'Клавиатура: вводите текст, Backspace — стереть, Enter — OK, Esc — отмена',
    'Controller: Cross (A) = OK, Circle (B) = cancel': 'Контроллер: Крест (A) — OK, Круг (B) — отмена',
    'Not saved': 'Не сохранено',
    'The game could not write its save. The save from before is kept.': 'Игре не удалось записать сохранение. Предыдущее сохранение не тронуто.',
    'Platinum trophy earned': 'Получен платиновый трофей',
    'Gold trophy earned': 'Получен золотой трофей',
    'Silver trophy earned': 'Получен серебряный трофей',
    'Bronze trophy earned': 'Получен бронзовый трофей',
    'Preparing shaders': 'Подготовка шейдеров',
    'Preparing pipelines': 'Подготовка конвейеров',
    'Preparing shaders %u / %u%s': 'Подготовка шейдеров %u / %u%s',
    'Preparing pipelines %u / %u%s': 'Подготовка конвейеров %u / %u%s',
    'Your graphics driver is compiling the shaders again (after a driver update or when its cache was cleared). The game continues when this is done.': 'Драйвер видеокарты снова компилирует шейдеры (после обновления драйвера или очистки его кэша). Игра продолжится, когда это закончится.',
    'This happens once, before your first launch. Later launches start straight away.': 'Это происходит один раз, перед первым запуском. Следующие запуски начинаются сразу.',
    'Step 1 of 2: loading shaders': 'Шаг 1 из 2: загрузка шейдеров',
    'Step 1 of 2: building shaders from your game files': 'Шаг 1 из 2: сборка шейдеров из файлов игры',
    'Finishing...': 'Завершение...',
    '{} / {} files': '{} / {} файлов',
    'Moving the shader cache into one file (only this once) %u / %u files%s': 'Перенос кэша шейдеров в один файл (только один раз) %u / %u файлов%s',
    'Step 1 of 3: loading shaders': 'Шаг 1 из 3: загрузка шейдеров',
    'Step 1 of 3: building shaders from your game files': 'Шаг 1 из 3: сборка шейдеров из файлов игры',
    'Starting...': 'Запуск...',
    'If a large shader cache causes problems: in the launcher, clear the shader cache and turn off': 'Если большой кэш шейдеров вызывает проблемы: в лаунчере очистите кэш шейдеров и выключите',
    'Advanced > Shader preparation.': '«Дополнительно > Подготовка шейдеров».',
    'Finding the shaders in your game files (only this once) %.1f / %.1f GB%s': 'Поиск шейдеров в файлах игры (только один раз) %.1f / %.1f ГБ%s',
    'about {:.0f} min left': 'осталось около {:.0f} мин',
    'about {:.0f} s left': 'осталось около {:.0f} с',
    'about {} min {} s left': 'осталось около {} мин {} с',
    'about {} s left': 'осталось около {} с',
    'Uncharted: saving the prepared shaders, {} left': 'Uncharted: сохранение подготовленных шейдеров, осталось {}',
    'a few seconds left': 'осталось несколько секунд',
    'Load game': 'Загрузить игру',
    'Save game': 'Сохранить игру',
    'New save': 'Новое сохранение',
    'Saves': 'Сохранения',
    'Your games': 'Ваши игры',
    'No games yet: they appear once the game has saved.': 'Игр пока нет: они появятся после того, как игра сохранится.',
    'Practice mode: load or delete your games once the game has restarted.': 'Режим тренировки: загружайте или удаляйте свои игры после перезапуска игры.',
    'Load game {}? The game restarts and Continue starts there.': 'Загрузить игру {}? Игра перезапустится, и «Продолжить» начнётся отсюда.',
    'Delete game {}? It moves to the savedata-deleted folder (not erased).': 'Удалить игру {}? Она переместится в папку savedata-deleted (не будет стёрта).',
    'Put game {} back as it was before it was saved over? The game restarts and Continue starts there. The save it replaces becomes the next Undo.': 'Вернуть игру {} такой, какой она была до перезаписи? Игра перезапустится, и «Продолжить» начнётся отсюда. Заменяемое сохранение станет следующим откатом.',
    'Delete the Undo copy? It moves to the deleted folder (not erased).': 'Удалить копию для отмены? Она переместится в папку удалённых (не будет стёрта).',
    "Your games, as in the game's own Save and Load lists. Treasures, unlocks and trophies are not changed.": 'Ваши игры, как в собственных списках сохранения и загрузки игры. Сокровища, награды и трофеи не меняются.',
    'That game is not there any more.': 'Этой игры больше нет.',
    'The game you are playing is not deleted.': 'Игру, в которую вы играете, удалить нельзя.',
    'Could not delete it.': 'Не удалось удалить.',
    'Game {} deleted (moved to savedata-deleted).': 'Игра {} удалена (перемещена в savedata-deleted).',
    'There is nothing to undo.': 'Нечего отменять.',
    'The Undo copy is deleted (moved to the deleted folder).': 'Копия для отмены удалена (перемещена в папку удалённых).',
    'Where to save': 'Куда сохранить',
    'Save over this game?': 'Сохранить поверх этой игры?',
    'Yes, save over it': 'Да, сохранить поверх',
    'No': 'Нет',
    'Game {}': 'Игра {}',
    'Game {} - the one you are playing': 'Игра {} — та, в которую вы играете',
    'No picture': 'Нет картинки',
    'Undo - Game {} as it was before it was saved over': 'Откат — игра {} такой, какой она была до перезаписи',
    'Kept {}': 'Сохранено {}',
    "There is no room for another game: delete one in the game's save list first.": 'Для ещё одной игры нет места: сначала удалите одну в списке сохранений игры.',
    'OK': 'OK',
    'Delete': 'Удалить',
    'Delete: press again': 'Удалить: нажмите ещё раз',
    'Up/Down or D-pad: choose   Enter or Cross (A): OK   Esc or Circle (B): cancel': 'Вверх/вниз или крестовина: выбор   Enter или Крест (A): OK   Esc или Круг (B): отмена',
    'Mouse: point to choose, click = OK, right button = cancel': 'Мышь: наведите для выбора, щелчок — OK, правая кнопка — отмена',
    'Press Delete or Triangle (Y) AGAIN to delete this save (it goes to savedata-deleted)': 'Нажмите Delete или Треугольник (Y) ЕЩЁ РАЗ, чтобы удалить это сохранение (оно переместится в savedata-deleted)',
    'Delete or Triangle (Y): delete this save': 'Delete или Треугольник (Y): удалить это сохранение',
    'Select a save, then Delete or Triangle (Y) to delete it': 'Выберите сохранение, затем Delete или Треугольник (Y), чтобы удалить его',
    'Your game': 'Ваша игра',
    'Current save - where Continue starts': 'Текущее сохранение — отсюда начинается «Продолжить»',
    'Your save slots (made with Save here: Insert > Save slots)': 'Ваши слоты сохранений (создаются через «Сохранить сюда»: Insert > Слоты сохранений)',
    'Undo': 'Откат',
    'Slot {}': 'Слот {}',
    'Saved {}': 'Сохранено {}',
    'Undo last load - back to your save from before it': 'Отменить последнюю загрузку — вернуться к сохранению, которое было до неё',
    'Undo the load of {} - back to your save from before it': 'Отменить загрузку {} — вернуться к сохранению, которое было до неё',
    "Aiming: times the mouse sensitivity while aiming (1.00 the same as looking around). Vertical: times it for up and down. Camera up and down: the normal camera's up and down only (it moves along the game's arc, slower than sideways). Ctrl+click to type a value.": 'Прицеливание: во сколько раз меняется чувствительность мыши при прицеливании (1,00 — как при обычном осмотре). По вертикали: то же для движения вверх и вниз. Камера вверх-вниз: только движение обычной камеры вверх и вниз (оно идёт по дуге игры, медленнее, чем в стороны). Ctrl+щелчок — ввести значение.',
    'Save a copy into a slot as well': 'Сохранить копию ещё и в слот',
    'Slot {} - empty': 'Слот {} — пусто',
    'Your game saves as usual, and a copy goes here': 'Ваша игра сохраняется как обычно, и копия попадает сюда',
    "Paper white: the brightness of white in the game, the HUD and the menus. Peak: your display's peak brightness. Both start from the launcher's values each time the game starts.": 'Бумажный белый: яркость белого в игре, интерфейсе и меню. Пик: пиковая яркость вашего дисплея. Оба значения берутся из лаунчера при каждом запуске игры.',
    "Scene HDR (the game's own highlights)": 'HDR сцены (собственные блики игры)',
    'Exposure': 'Экспозиция',
    'Highlights start': 'Начало бликов',
    'Where HDR brightness begins: higher keeps sunlit surfaces at paper white; only bright highlights go brighter.': 'С какой яркости начинается HDR: чем выше, тем дольше освещённые солнцем поверхности остаются на уровне бумажного белого; ярче становятся только яркие блики.',
    'Saturation': 'Насыщенность',
    'Highlight saturation': 'Насыщенность бликов',
    'Contrast': 'Контраст',
    'Colour restoration': 'Восстановление цвета',
    'Blowout restoration': 'Восстановление пересветов',
    'Hue correction': 'Коррекция оттенка',
    'Per-channel tone mapping': 'Потканальное тональное отображение',
    "The tone mapping of the game's scene into HDR (RenoDX). Colour restoration brings back the colour strength of the game's own grading (per-channel chrominance correction); blowout restoration keeps colour in highlights that would turn white; hue correction keeps the game's hues. Per-channel tone mapping: each colour channel on its own, as the game's curve does (richer colours, bright ones shift towards white); off: by brightness.": 'Тональное отображение сцены игры в HDR (RenoDX). Восстановление цвета возвращает насыщенность цветов оригинальной цветокоррекции игры (поканальная коррекция цветности); восстановление пересветов сохраняет цвет в бликах, которые стали бы белыми; коррекция оттенка сохраняет оттенки игры. Потканальное тональное отображение: каждый цветовой канал отдельно, как у кривой игры (цвета богаче, яркие смещаются к белому); выкл.: по яркости.',
    "The game's picture in HDR (menus, videos, no scene HDR)": 'Картинка игры в HDR (меню, видео, без HDR сцены)',
    'Gamma': 'Гамма',
    'Picture saturation': 'Насыщенность картинки',
    "Gamma: 2.2 is the display the games were made for; 2.4 gives deeper shadows. Saturation: 1.00 is the game's own colour; above it colours get stronger, using the wider colour range of HDR.": 'Гамма: 2,2 — дисплей, для которого делались игры; 2,4 даёт более глубокие тени. Насыщенность: 1,00 — собственный цвет игры; выше — цвета сильнее, за счёт более широкого цветового охвата HDR.',
    'Gamut expansion': 'Расширение гаммы',
    'Spreads colours into the HDR colour range, like wide-gamut monitors show SDR; 0 = accurate colours, 1 = as a P3 monitor, 2 = the full HDR range. Brightness stays the same.': 'Распределяет цвета по цветовому диапазону HDR, как широкоформатные мониторы показывают SDR; 0 — точные цвета, 1 — как на мониторе P3, 2 — весь диапазон HDR. Яркость не меняется.',
    'Reset HDR settings': 'Сбросить настройки HDR',
    'Tone mapping': 'Тональное отображение',
    'Knee': 'Колено',
    'Highlight strength': 'Сила бликов',
    'SDR|HDR compare': 'Сравнение SDR|HDR',
    "RenoDX: the earlier mapping (the sliders below). Game curve extended: the game's own filmic curve exactly up to its turning point, then straight on into HDR (as RenoDX's The Last of Us Part II mod). SDR + highlights: the game's SDR picture exactly below the knee, the scene's own brightness above it. Compare: the left part of the screen shows the SDR picture (0 = off).": 'RenoDX: прежнее отображение (ползунки ниже). Кривая игры продлена: собственная кинематографическая кривая игры точно до её точки перегиба, дальше прямо в HDR (как в моде RenoDX для The Last of Us Part II). SDR + блики: SDR-картинка игры точно ниже колена, выше него — собственная яркость сцены. Сравнение: левая часть экрана показывает SDR-картинку (0 — выкл.).',
    'Vivid HUD': 'Яркий интерфейс',
    "The HUD in wider colours, as a wide-gamut monitor shows SDR. Off: the HUD's exact colours.": 'Интерфейс в более широких цветах, как широкоформатный монитор показывает SDR. Выкл.: точные цвета интерфейса.',
    'LB / L1': 'LB / L1',
    'RB / R1': 'RB / R1',
    'LT / L2': 'LT / L2',
    'RT / R2': 'RT / R2',
    'Start / Options': 'Start / Options',
    'Back / Share': 'Back / Share',
    '3840 × 2160 (4K)': '3840 × 2160 (4K)',
    '3840 × 2160 (16:9, 4K)': '3840 × 2160 (16:9, 4K)',
    'FIFO Relaxed': 'FIFO Relaxed',
    '120 FPS': '120 FPS',
    '30 FPS': '30 FPS',
    '45 FPS': '45 FPS',
    '60 FPS': '60 FPS',
    '90 FPS': '90 FPS',
    '144 FPS': '144 FPS',
    'Uncharted': 'Uncharted',
    '4x': '4x',
    '8x': '8x',
    '16x': '16x',
    'TAA': 'TAA',
    'NVIDIA DLSS / DLAA (GeForce RTX)': 'NVIDIA DLSS / DLAA (GeForce RTX)',
    'K (DLSS 4)': 'K (DLSS 4)',
    'L (DLSS 4.5)': 'L (DLSS 4.5)',
    'M (DLSS 4.5)': 'M (DLSS 4.5)',
    'NVIDIA DLSS Frame Generation (GeForce RTX 40/50)': 'Генерация кадров NVIDIA DLSS (GeForce RTX 40/50)',
    'Español': 'Español',
    'Português': 'Português',
    'Français': 'Français',
    'Русский': 'Русский',
    'Deutsch': 'Deutsch',
    'Italiano': 'Italiano',
    '日本語': '日本語',
    "Drake's Fortune": "Drake's Fortune",
    'Among Thieves': 'Among Thieves',
    "Drake's Deception": "Drake's Deception",
    'You are at this checkpoint.': 'Вы на этой контрольной точке.',
    'Go to {}?': 'Перейти к {}?',
    'The menu opens with a key of the keyboard.': 'Меню открывается клавишей клавиатуры.',
    'How far the camera turns for a mouse movement.': 'Насколько поворачивается камера при движении мыши.',
    'Times the mouse sensitivity while aiming (right mouse button or L2): 1.00 turns as fast as looking around, 0.50 half as fast for finer aim.': 'Во сколько раз меняется чувствительность мыши при прицеливании (правая кнопка мыши или L2): 1,00 — поворот так же быстро, как при осмотре, 0,50 — вдвое медленнее для более точного прицела.',
    'Times the up and down speed of the normal camera only (not while aiming). That camera moves up and down along the game’s own arc, as with the right stick, which is slower than turning sideways; 2 to 4 brings it close.': 'Во сколько раз меняется скорость движения вверх и вниз только у обычной камеры (не при прицеливании). Эта камера движется вверх и вниз по собственной дуге игры, как при правом стике, что медленнее, чем поворот в стороны; значения от 2 до 4 приближают её к нему.',
    'Cross (A), Enter or a click, then press a key or a mouse button (the wheel counts too); Esc cancels. Left and right choose the first or the second binding; Square (X), Delete or a click on the small x removes it.': 'Крест (A), Enter или щелчок, затем нажмите клавишу или кнопку мыши (колесо тоже подходит); Esc отменяет. Влево и вправо — выбор первого или второго назначения; Квадрат (X), Delete или щелчок по маленькому x удаляет его.',
    'Menu': 'Меню',
    'The key that opens and closes this menu; L3 + R3 on the controller does too, unless that is turned off in the Controller group. Cross (A), Enter or a click, then press the key; Esc cancels.': 'Клавиша, которая открывает и закрывает это меню; L3 + R3 на контроллере делает то же самое, если это не выключено в группе «Геймпад». Крест (A), Enter или щелчок, затем нажмите клавишу; Esc отменяет.',
    'Set by the environment: {}': 'Задано окружением: {}',
    'Applies after restarting the game': 'Применится после перезапуска игры',
    'Rendering {}': 'Рендеринг {}',
    'Uncharted — settings': 'Uncharted — настройки',
    'The settings file could not be written: changes hold until the game ends.': 'Не удалось записать файл настроек: изменения действуют до закрытия игры.',
    '{} change applies after restarting the game': 'Изменений: {} — применятся после перезапуска игры',
    '{} changes apply after restarting the game': 'Изменений: {} — применятся после перезапуска игры',
    'L1 / R1 or Q / E: page    Left / Right: change    Circle (B) or Esc: close': 'L1 / R1 или Q / E: страница    Влево / вправо: изменить    Круг (B) или Esc: закрыть',
    'Continue': 'Продолжить',
    'Quit game': 'Выйти из игры',
    'Restart the game now? It starts again with the new settings; Continue goes on from your last checkpoint.': 'Перезапустить игру сейчас? Она запустится снова с новыми настройками; «Продолжить» начнётся с вашей последней контрольной точки.',
    'Restart': 'Перезапустить',
    'Quit the game? Progress since the last checkpoint is lost.': 'Выйти из игры? Прогресс с последней контрольной точки будет потерян.',
    'Restart now? Continue goes on from your last checkpoint.': 'Перезапустить сейчас? «Продолжить» начнётся с вашей последней контрольной точки.',
    'Type on the keyboard: Enter saves, Esc cancels.': 'Введите с клавиатуры: Enter сохраняет, Esc отменяет.',
    'FPS counter': 'Счётчик FPS',
    'Full panel': 'Полная панель',
    'Minimal': 'Минимум',
    'Standard': 'Стандарт',
    'Everything': 'Всё',
    'Custom': 'Своя',
    '60 frames': '60 кадров',
    '120 frames': '120 кадров',
    '240 frames': '240 кадров',
    '480 frames': '480 кадров',
    "Drake's journal": 'Дневник Дрейка',
    'Classic': 'Классика',
    'Automatic (Windows)': 'Автоматически (Windows)',
    'Frames': 'Кадры',
    'Performance display': 'Показатели производительности',
    'The corner of the screen the performance display sits in.': 'Угол экрана, в котором находятся показатели производительности.',
    'Size': 'Размер',
    'The size of the performance display, in percent; the Menu size applies on top of it.': 'Размер показателей производительности в процентах; размер меню применяется поверх него.',
    'Background': 'Фон',
    'How strong the dark background behind the performance display is: 0% shows the numbers alone, over the picture.': 'Насколько сильным будет тёмный фон за показателями производительности: 0% — только цифры поверх картинки.',
    'Panel shows': 'Панель показывает',
    "What the full panel shows. Minimal: the frame rate, its lows and the graph. Standard adds the graphics card, the processor, memory and the picture. Everything adds the engine's own timings and the hardware names. Custom: choose each part below. What is not shown is not measured.": 'Что показывает полная панель. Минимум: частоту кадров, худшие кадры и график. Стандарт добавляет видеокарту, процессор, память и картинку. Всё добавляет собственные тайминги движка и названия оборудования. Своя: выберите каждую часть ниже. То, что не показывается, не измеряется.',
    'Lows': 'Худшие кадры',
    'average': 'среднее',
    'BENCHMARK': 'ТЕСТ ПРОИЗВОДИТЕЛЬНОСТИ',
    'Scene': 'Сцена',
    'Frames over 33 ms': 'Кадры дольше 33 мс',
    'Textures': 'Текстуры',
    'evict %.0f/s': 'выгружено %.0f/с',
    'again %.0f/s': 'повторно %.0f/с',
    'stalls %.1f/s': 'задержки %.1f/с',
    'The frame rate of the slowest 1% and 0.1% of the frames of the last ten seconds, and the longest frame of the last second.': 'Частота кадров для самых медленных 1% и 0,1% кадров за последние десять секунд и самый долгий кадр за последнюю секунду.',
    'Frame-time graph': 'График времени кадра',
    "The game's frame times as a line: a spike is a hitch.": 'Время кадров игры в виде линии: всплеск — это подтормаживание.',
    'Graphics card': 'Видеокарта',
    'How busy the graphics card is.': 'Насколько загружена видеокарта.',
    'Video memory': 'Видеопамять',
    "The graphics card's memory in use, its size and the game's share.": 'Используемая память видеокарты, её объём и доля игры.',
    'Processor': 'Процессор',
    "How busy the processor is, and the game's share.": 'Насколько загружен процессор и какая доля приходится на игру.',
    'Memory': 'Память',
    "The PC's memory in use, its size and the game's share.": 'Используемая память ПК, её объём и доля игры.',
    'Temperatures, power and clock': 'Температуры, питание и частота',
    "The graphics card's temperature and power draw and the processor's temperature beside their load, and the graphics card's clock beside its name. Not every PC reports all of them.": 'Температура и потребляемая мощность видеокарты и температура процессора рядом с их загрузкой, а также частота видеокарты рядом с её названием. Не каждый ПК сообщает всё это.',
    'The anti-aliasing, the render size, frame generation, the presentation and HDR.': 'Сглаживание, размер рендеринга, генерация кадров, вывод кадров и HDR.',
    'Engine': 'Движок',
    "The port's own timings: the graphics card's work per frame, shaders built while playing, waits.": 'Собственные тайминги порта: работа видеокарты за кадр, шейдеры, собранные во время игры, ожидания.',
    'Hardware names': 'Названия оборудования',
    'The names of the graphics card and the processor.': 'Названия видеокарты и процессора.',
    'Graph height': 'Высота графика',
    'The height of the frame-time graph, in percent of its normal height.': 'Высота графика времени кадра в процентах от обычной.',
    'Graph length': 'Длина графика',
    'How many of the last frames the graph shows.': 'Сколько последних кадров показывает график.',
    'Performance display look': 'Вид индикатора производительности',
    "How the performance display looks, whatever the Menu style. Classic: a dark card with a gold accent. Uncharted: no card; the numbers in the game's own font with a soft shadow, the graph a thin line. Minimal: only the frame rate (and the frame time with the full panel), small, with a dark outline.": 'Как выглядит индикатор производительности, независимо от стиля меню. Классика: тёмная карточка с золотым акцентом. Uncharted: без карточки; цифры шрифтом самой игры с мягкой тенью, график тонкой линией. Минимум: только частота кадров (и время кадра при полной панели), мелко, с тёмной обводкой.',
    'Number tint': 'Оттенок цифр',
    "The colour of the Uncharted look's numbers: white, or a warm sepia like ink on parchment.": 'Цвет цифр в виде Uncharted: белый или тёплая сепия, как чернила на пергаменте.',
    'White': 'Белый',
    'Sepia': 'Сепия',
    'Saved as game {}.': 'Сохранено как игра {}.',
    'A new game from where you are now: your last checkpoint, as the game last saved it. The game you are playing stays the one in play; the new one is a copy you can load later.': 'Новая игра с того места, где вы сейчас: последняя контрольная точка, как игра сохранила её в последний раз. Текущая игра остаётся той, в которую вы играете; новая — копия, которую можно загрузить позже.',
    'Not in practice mode: the game is saving to a practice copy. Keep this progress on the Checkpoints page makes a game of it.': 'Не в режиме тренировки: игра сохраняется в тренировочную копию. «Сохранить этот прогресс» на странице контрольных точек сделает из неё игру.',
    'Nothing to save yet: the game has not saved.': 'Пока нечего сохранять: игра ещё не сохранялась.',
    'Empty': 'Пусто',
    'Only with HDR, which is off in this session.': 'Только с HDR, который в этом сеансе выключен.',
    'Only with NVIDIA DLSS as the anti-aliasing.': 'Только при сглаживании NVIDIA DLSS.',
    'Only with an anti-aliasing other than Off.': 'Только при сглаживании, отличном от «Выкл.».',
    'Only with frame generation on.': 'Только при включённой генерации кадров.',
    "Only with the Drake's journal menu style.": 'Только со стилем меню «Дневник Дрейка».',
    'Only with the Uncharted look of the performance display.': 'Только с видом Uncharted индикатора производительности.',
    'Only with the Classic look of the performance display.': 'Только с классическим видом индикатора производительности.',
    '— needs the FSR 4 files: in the launcher, Display > AMD FSR 4 files > Download FSR 4 files': '— нужны файлы FSR 4: в лаунчере, «Экран» > «Файлы AMD FSR 4» > «Скачать файлы FSR 4»',
    '— only with DLSS frame generation': '— только с генерацией кадров DLSS',
    'L1 / R1 or Q / E: page    Cross (A) ×2 or double-click: go there    Right: more    Circle (B) or Esc: close': 'L1 / R1 или Q / E: страница    Крест (A) ×2 или двойной щелчок: перейти    Вправо: ещё    Круг (B) или Esc: закрыть',
    'Text font': 'Шрифт текста',
    "The font of this menu's running text, such as this description. Auto: Source Sans 3 in the Uncharted and Classic menu styles, EB Garamond in Drake's journal. Bundled: DejaVu Sans, the port's plain font. Characters a font does not have (Japanese, and Cyrillic in Crimson Pro) come from the bundled fonts.": 'Шрифт основного текста этого меню, например этого описания. Авто: Source Sans 3 в стилях меню Uncharted и «Классика», EB Garamond в дневнике Дрейка. Встроенный: DejaVu Sans, простой шрифт порта. Символы, которых в шрифте нет (японские, а в Crimson Pro и кириллица), берутся из встроенных шрифтов.',
    'Source Sans 3': 'Source Sans 3',
    'Fira Sans': 'Fira Sans',
    'EB Garamond': 'EB Garamond',
    'Crimson Pro': 'Crimson Pro',
    'Auto': 'Авто',
    'Bundled': 'Встроенный',
    'Pause while the menu is open': 'Пауза, пока открыто меню',
    'The game stands still while this menu is open, its sound too, and goes on from the same moment when you close it. Changes to the picture show once the game runs again.': 'Пока открыто это меню, игра стоит на месте, и её звук тоже; когда вы его закрываете, она продолжается с того же момента. Изменения изображения видны, когда игра снова пойдёт.',
    'Menu style': 'Стиль меню',
    'Journal look': 'Вид дневника',
    "How strongly the text of Drake's journal stands out from its paper: the paper as it is, a lighter wash behind the text, or stronger ink on a lighter sheet.": 'Насколько текст дневника Дрейка выделяется на бумаге: бумага как есть, более светлый фон за текстом или более тёмные чернила на более светлом листе.',
    'A: ink on the paper': 'A: чернила на бумаге',
    'B: lighter behind the text': 'B: светлее за текстом',
    'C: stronger ink, lighter paper': 'C: темнее чернила, светлее бумага',
    "How this menu looks. Uncharted: as the games' own menus, the pages in a list on the left, in the game's own font (read from your game files). Drake's journal: the same on a sheet of paper, in ink. Classic: a dark window with gold accents and the pages as tabs along the top.": 'Как выглядит это меню. Uncharted: как собственные меню игр, страницы списком слева, шрифтом самой игры (читается из файлов вашей игры). Дневник Дрейка: то же на листе бумаги, чернилами. Классика: тёмное окно с золотыми акцентами и страницами в виде вкладок сверху.',
    'Menu sounds': 'Звуки меню',
    "The games' own menu sounds in this menu, read from your game files: how loud they are; 0% turns them off.": 'Собственные звуки меню игр в этом меню, читаются из файлов вашей игры: громкость; 0% выключает их.',
    'Menu size': 'Размер меню',
    'The size of this menu and of the performance display, in percent of their normal size (which follows the height of the picture).': 'Размер этого меню и показателей производительности в процентах от обычного (он зависит от высоты картинки).',
    'Quality': 'Качество',
    'Final picture': 'Итоговая картинка',
    "How the brighter highlights of the games' own scenes (see HDR above) are made. SDR + highlights: the game's SDR picture as it is; only what is brighter than a knee gets the scene's own brightness. Game curve extended: the game's own film curve up to its turning point, then straight on into HDR. RenoDX tone mapping: the RenoDX tone mapper with its own picture settings.": 'Как создаются более яркие блики собственных сцен игр (см. HDR выше). SDR + блики: SDR-картинка игры как есть; только то, что ярче колена, получает собственную яркость сцены. Кривая игры продлена: собственная кинематографическая кривая игры до точки перегиба, дальше прямо в HDR. Тональное отображение RenoDX: тональный преобразователь RenoDX со своими настройками картинки.',
    'Menu brightness (nits)': 'Яркость меню (нит)',
    'The brightness of white in this menu, the performance display and the port’s other pages and notices, apart from the game’s paper white. Lower it if the menu glares in a dark room.': 'Яркость белого в этом меню, показателях производительности и прочих страницах и уведомлениях порта, отдельно от бумажного белого игры. Уменьшите, если меню слепит в тёмной комнате.',
    "The language of the launcher and of this menu. The game's own language is Language above.": 'Язык лаунчера и этого меню. Язык самой игры задаётся выше, в пункте «Язык».',
    'Start': 'Начало',
    'Unlocks': 'Разблокировки',
    'Each cheat only affects its own game. In the game it switches at once, while you play.': 'Каждый чит действует только в своей игре. В игре он включается сразу, пока вы играете.',
    'Developer mode only affects its own game; it is set when the game starts.': 'Режим разработчика действует только в своей игре; он задаётся при запуске игры.',
    'The text of developer mode, shown or hidden while you play.': 'Текст режима разработчика, показываемый или скрытый во время игры.',
    "Each game's shaders are built once for your graphics card, so play does not stutter when it meets a new one. In the background the game starts at once but stutters until it is done.": 'Шейдеры каждой игры собираются один раз под вашу видеокарту, чтобы при встрече с новым шейдером игра не подтормаживала. В фоновом режиме игра запускается сразу, но подтормаживает, пока сборка не закончится.',
    'How many CPU cores the shader preparation uses before playing.': 'Сколько ядер процессора использует подготовка шейдеров перед игрой.',
    'native': 'родное',
    'supersampled': 'суперсэмплинг',
    'max %.1f ms': 'макс. %.1f мс',
    'of %.1f GB': 'из %.1f ГБ',
    'game %.1f GB': 'игра %.1f ГБ',
    'game %.0f %%': 'игра %.0f %%',
    'ENGINE': 'ДВИЖОК',
    'GPU work per frame': 'Работа видеокарты за кадр',
    '%.2f ms  ·  busy %.0f %%': '%.2f мс  ·  занято %.0f %%',
    'GPU feed busy': 'Загрузка подачи на видеокарту',
    'Shaders built while playing': 'Шейдеры, собранные во время игры',
    'Shaders built in the background': 'Шейдеры, собранные в фоне',
    'Waiting for shaders': 'Ожидание шейдеров',
    'Frame limit wait': 'Ожидание лимита кадров',
    'PICTURE': 'КАРТИНКА',
    'Render size': 'Размер рендеринга',
    'Output size': 'Размер вывода',
    'off': 'выкл.',
    'on': 'вкл.',
    '%s %dx  ·  %.0f shown': '%s %dx  ·  показано %.0f',
    '%s %dx  ·  idle': '%s %dx  ·  простой',
    'On': 'Вкл.',
    'Graphics': 'Графика',
    'English': 'English',
    'Window': 'Окно',
    'Effects': 'Эффекты',
    'Performance': 'Производительность',
}
