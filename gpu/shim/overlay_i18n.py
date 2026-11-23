# The in-game menu's translations (the overlay, Insert or L3+R3): the one place they are edited.
# After a change run `python tools/make_overlay_i18n.py` (writes bbport_overlay_i18n.inc, which the build uses) and
# `python tools/make_overlay_i18n.py --check` (every text marked T(), TI(), N_() or tr() in bbport_overlay.cpp and
# bbport_saves.cpp has all six languages with the same %s / {} placeholders). New Japanese characters also need the
# font subset rebuilt: tools/make_overlay_font_ja.py.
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
}
