# Rive Player — plugin After Effects (prototype, 05/12/2026)

Effet SmartFX « Rive » › « Rive Player » (match name `RIVE RivePlayer`) : rend un fichier Rive dans le calque, avec le
temps et les propriétés du ViewModel en paramètres à clés. But : retimer une animation Rive dans AE sans re-rendre de
séquence PNG.

**État : installé dans `~/AE-Dev-Plugins/` (lié depuis `Plug-Ins/RiveDev` d'AE 2026) et testé dans After Effects 26
le 05/12** — projet vide, 5 captures `saveFrameToPng` :
- `film_postfx.riv`, Layer time décoché, clés Time 0 s→0, 2 s→4, 4 s→1 : les images de la comp à 1 s et 3 s sont
  identiques au pixel près (différence moyenne 0) à `rv_frame -t 2` et `-t 2.5` ;
- clé sur N3 (`vignette`) 0,35 → 1 : la vignette s'assombrit dans le calque ;
- deux calques sur `blob_bounce.riv` (dont un décalé de 3 s et réduit à 40 %) : chacun joue à son temps.

- `samples/globe.riv`, clés Time 0→0, 2 s→4, 6 s→5 : comp à 1 s, 2 s et 1,52 s identiques au
  pixel près à `rv_frame -t 2`, `-t 4`, `-t 3.04` (3 captures de plus, même jour).

Non vérifié dans AE : la transparence sur un fichier à fond vide, le bouton « Load… » (boîte de fichier, manuel),
les projets 16/32 bpc, la lecture d'un dossier projet CLI. Source par script : écrire `id<TAB>chemin` dans
`sources.tsv` puis `effet.property(1).setValue(id)`.

## Ajouts du 05/12 au soir (0.1.1) — PAS encore installés dans AE

- **Choix de l'artboard** (paramètre 3). Vérifié hors AE avec `rv_frame` : `--artboards` liste les 22 artboards de
  `film_social.riv`, `-a 1` donne la même image que le défaut, `-a 3` une autre, `-a 99` une erreur propre ; en
  dossier projet (`film_postfx`, Main / Film) le CLI est relancé avec `--artboard=<nom>`. Les valeurs par défaut du
  ViewModel de l'artboard choisi vont dans N/B/C. Pas testé dans AE (demande AE fermé pour installer).
- **Lecteur `.riv` scindé** : `src/RvRiveSource.inl` (commun) + `src/RvRive.mm` (Metal) + `src/RvRive_d3d11.cpp`
  (Direct3D 11). Après la scission, images identiques au bit près sur macOS (mêmes md5 qu'avant).
- **Portage Windows** : `RvCore.cpp` (processus CLI par CreateProcess, chemins UTF-16, `%APPDATA%\RivePlayer`),
  `RvImage_win.cpp` (PNG par WIC), `RvDialog_win.cpp`, `build.ps1`, `pipl_win.cmake`, job CI
  `rive-player-windows`. **Jamais chargé dans AE Windows** ; le `.aex` lui-même n'est pas compilé en CI (le SDK AE
  n'y est pas), seuls le cœur, le runtime et `rv_frame.exe` le sont.

## Ce qu'il lit

| source choisie | lecteur | vitesse (1920×1080, M4 Max) |
|---|---|---|
| un **`.riv`** (export de l'éditeur, `rive --publish`, `build/*.riv`) | rive-runtime + Rive Renderer sur Metal, dans le plugin | 1–20 ms par image, vrai alpha |
| un **dossier projet Rive CLI** (`rive.yaml`), sources non publiées | le `rive` CLI en flux de commandes | 300–500 ms par image avec alpha |

Le lecteur direct joue le Luau (signé ou non : runtime compilé avec `--with_rive_tools`), le texte, les layouts, les
canvas de script (post-effets), les shaders WGSL des scripts et l'API audio (muette : aucun son ne sort d'AE). Pour
qu'un projet CLI soit fluide dans AE : le publier (`rive <projet> --publish=local`, compté sur un Workspace) et
choisir le `.riv`. Le dossier projet reste utile tant qu'on modifie les sources (lien vivant, sans publier).

## Ce qui existe déjà ailleurs (recherche du 05/12)

- Aucun effet AE / Premiere / OFX ne rend un `.riv` dans un calque. « Riv Player » (zimoby, Gumroad, extension ZXP)
  n'est qu'un panneau d'aperçu interactif : rien dans la comp, rien à clés.
- `rive-app/rive-runtime` (MIT) : runtime C++ + Rive Renderer. Un build normal n'exécute que les scripts **signés** ;
  un build `--with_rive_tools` accepte les non signés.
- `medcelerate/TDRive` : plugin TouchDesigner qui fait la même chose (rive-runtime + renderer Metal/D3D11).

## Architecture

- `src/RvCore.{h,cpp}` — `rv::Source::frame(temps, valeurs, largeur, hauteur, alpha)` → RGBA8 prémultiplié. Sans SDK
  AE. `Source::open` aiguille : chemin en `.riv` → lecteur direct, dossier / `rive.yaml` → flux CLI.
- `src/RvRive.mm` — **lecteur direct**. Un device Metal + un `RenderContext` pour le processus. Le fichier est importé
  à travers une `DeferredSession` : chaque image est enregistrée (2D, canvas de script, passes GPU des scripts) puis
  rejouée sur le vrai contexte (`DeferredReplayer` + `Sink`), comme le fait `tests/player` du runtime ; sans cela
  `Canvas:beginFrame()` échoue. Rendu dans une texture RGBA8 privée, relue par blit. Jusqu'à 4 instances par
  fichier : deux calques sur le même `.riv` à des temps ou valeurs différents gardent chacun la leur.
- `src/RvCore.cpp` (`CliSource`) — **flux CLI** (`rive <dossier> --commands`) : processus headless gardé vivant
  (`data`, `advance`, `screenshot`). Le CLI rend sur fond opaque : deux copies de travail (fond d'artboard noir /
  blanc, dans `~/Library/Caches/RivePlayer/`) et alpha = 1 − (B − N). Le projet d'origine n'est jamais écrit ; une
  modification de ses fichiers resynchronise les copies.
- `src/RivePlayer.cpp` — l'effet. Paramètres (index ExtendScript) : 1 Source (id du registre
  `~/Library/Application Support/RivePlayer/sources.tsv`) · 2 bouton « Load… » (fichier `.riv` ou dossier) ·
  3 **Artboard** (0 = artboard par défaut du fichier, n = le n-ième ; le libellé affiche le nom, « Artboard 2/5 : Intro ») ·
  4 Layer time · 5 **Time (s)** (à clés = le retiming, actif quand Layer time est décoché) · 6 Transparent background ·
  7 **Live edit (fast)** (coché : une valeur modifiée est appliquée à l'état déjà atteint, donc temps réel même sur un script lourd ; décoché : rejeu depuis 0, déterministe mais ~2,4 s par changement sur particules_vent) · 8 **groupe « View Model »** (replié, contient tout ce qui suit, paramètres animables) · 9–20 N1..N12 (nombres du ViewModel) · 21–26 B1..B6 (booléens) · 27–30 C1..C4 (couleurs). Les index ont glissé de 1
  le 05/12 avec l'ajout d'Artboard, puis de 1 encore (début de groupe) avec le groupe View Model (ids 7 et 8) (les projets enregistrés suivent : AE retrouve les paramètres par leur id). Les paramètres génériques
  sont renommés d'après les propriétés du ViewModel et prennent leurs valeurs par défaut au chargement. Rendu à la
  résolution d'aperçu d'AE (moitié, quart…). Erreur → image vide, statut dans le nom du paramètre Source +
  `riveplayer.log`, jamais de boîte de dialogue.
- Temps : les state machines et scripts ne vont que vers l'avant. Avancer = pas de 1/60 s ; reculer = nouvelle
  instance rejouée depuis 0 (sans dessiner : ~20 ms pour 6 s en direct). Les valeurs du ViewModel sont appliquées à
  l'image demandée : exactes en lecture séquentielle, approchées quand on saute dans le temps.

## Mesures hors AE (`rv_frame`, M4 Max)

Lecteur direct, 1920×1080 avec alpha, première image 50–450 ms (compilation des shaders du renderer) puis :

| fichier | par image | remarque |
|---|---|---|
| `blob_bounce.riv` (physique Luau) | 1–11 ms | identique à la capture du CLI |
| `film_postfx.riv` (post-effet par canvas de script) | 2–6 ms | identique à la capture du CLI ; `-d vignette=1 -d grain=0.6` change bien l'image |
| `disco_lanes.riv` (jeu, API audio) | 1–5 ms | muet |
| `film_anim.riv` | 1–20 ms | 88 % de l'image transparente |
| deux lectures alternées du même fichier (5 s / 2 s) | 1 ms chacune | une instance par lecture |
| retour arrière de 6 s à 1 s | 6–7 ms | nouvelle instance rejouée depuis 0 |

Balayage des 38 `.riv` du dossier `07_CODE` (builds publiés + `riv_ref` de la communauté), 3 images chacun : 38 lus,
0 plantage. Un seul rendu incomplet : `ecran_epingles.riv` (publié le 27/10), dont les shaders `pins` et `pinshadow`
n'ont pas de variante Metal dans le fichier (WGSL, GLSL, HLSL, SPIR-V seulement) → `context:shader()` rend nil ; à
republier avec le CLI actuel pour vérifier.

Flux CLI (dossier projet) : balle Luau 640×360 avec alpha 7 ms par image ; globe 1920×1080 276–355 ms par
image en avançant, ~1,2 s pour reculer.

Pourquoi le globe reste lent (mesuré dans le flux de commandes, 05/12) : `advance` coûte 7–12 ms, c'est `screenshot`
qui coûte ~320 ms en 1080p et encore ~150 ms en 480×270 — donc environ la moitié vient du dessin de la scène par
son script (10 806 points retracés en Luau à chaque image), le reste de la capture (relecture GPU + PNG). Le plugin
ne peut pas descendre sous le temps d'un `screenshot`. Ce qui a été fait : une seule capture par image quand la
scène est opaque (détecté sur une image à deux captures, revérifié toutes les 30 images), état suivi par processus,
une capture d'amorçage après chargement ou changement de taille (la première sort légèrement différente : 569 Ko
contre 1,1 Mo ensuite). **Globe publié en `.riv`** (`samples/globe.riv`, `rive --publish=local` d'une copie, Workspace Mysteropodes, 05/12) lu
par le lecteur direct : **7–13 ms par image** en 1920×1080, image identique à la capture du CLI à 4 s (différence
moyenne 0,01). L'estimation « ~150 ms » faite avant mesure était fausse : le coût était dans la capture du CLI. Reste
le saut dans le temps : ~0,75 s pour avancer de 3 s d'un coup, ~0,5 s pour revenir à 2 s (pas de 1/60 s rejoués).

## Limites / suite

- State machine par défaut de l'artboard seulement.
- 8 bits par couche, pas de flou de mouvement, pas de déclencheurs ni de chaînes en paramètres, `ScriptInput*` non
  exposés (seul le ViewModel l'est : lier `temps` & co à des propriétés du ViewModel).
- Polices et images hors du `.riv` : cherchées à côté du fichier.
- Un projet que le CLI actuel ne compile plus (ex. `film_anim`, 3 101 erreurs) ne se lit pas en dossier ; son
  `.riv` déjà publié, lui, se lit.
- Non signé (ad hoc) : à signer Developer ID avant de le donner à quelqu'un d'autre.

## Build

Dépendances hors kDrive, dans `~/.cache/ae-plugin-deps/` : SDK AE, `rive-runtime` (commit 1dde319) compilé par

```bash
cd ~/.cache/ae-plugin-deps/rive-runtime/renderer && ../build/build_rive.sh ninja release --with_rive_tools --with_rive_scripting --with_rive_audio=external
```

(demande le composant Xcode « Metal Toolchain » : `xcodebuild -downloadComponent MetalToolchain`).

```bash
./build.sh            # plugin + rv_frame dans ~/.cache/ae-plugin-deps/build-RivePlayer (rien n'est chargé par AE)
./build.sh install    # copie dans ~/AE-Dev-Plugins — AE fermé, et seulement avec l'accord de l'utilisateur
~/.cache/ae-plugin-deps/build-RivePlayer/rv_frame <fichier.riv | projet> --props -t 1 -t 2 -d rayon=90 -s 1920x1080 -o /tmp/essai
```

## Retour en arrière et édition (06/12 au soir)

Mesuré dans AE sur `particules_vent.riv` (17 400 grains, script lourd) : après chaque changement de paramètre, AE met
en cache les images autour de la tête de lecture, donc aussi *avant*. Un script ne se rembobine pas : chaque pas en
arrière rejouait le fichier depuis 0 (3 s par image), ce qui bloquait l'interface.
- Un rejeu depuis 0 garde maintenant en mémoire les images juste avant le temps demandé (jusqu'à 48 images ou 256 Mo,
  au pas d'image de la comp) : les pas en arrière suivants sortent de la mémoire (0,2 ms au lieu de 3 s).
- Le rejeu s'interrompt dès qu'AE signale une action de l'utilisateur (`PF_ABORT`) ; l'avance déjà faite est gardée.
- Le journal note chaque rendu de plus de 100 ms et chaque rejeu depuis 0.
- `rv_frame --step 0.04` (pas d'image de l'hôte), `--edit chemin=valeur` et `--live` rejouent ces cas hors AE.

## Instance préparée en arrière-plan (06/12, fin de journée)

Reste de latence mesuré dans AE après le correctif précédent : chaque rejeu depuis 0 commençait par l'init du script
(`particules_vent` : 4 s de préchauffage simulés, environ 1,9 s, non interruptible). Profil d'une image en lecture
continue : interpréteur Luau ≈ 40 %, envoi GPU + relecture ≈ 30 %, dessin du script ≈ 20 %, rejeu enregistré ≈ 10 % ;
recompiler l'interpréteur en `-O3` au lieu de `-Os` n'apporte rien (essai annulé).
- `RvRiveSource.inl` garde une instance neuve prête d'avance, fabriquée par un fil d'arrière-plan : il réimporte le
  fichier dans une session d'enregistrement sans contexte de rendu lié (rien ne peut toucher le GPU), puis le contexte
  est lié quand un rendu adopte l'instance (liaison tardive prévue par rive-runtime). Dès qu'une instance est
  consommée, la suivante se prépare.
- Réservé aux fichiers dont les scripts n'utilisent ni canevas ni passe GPU (détecté au premier dessin, noté au
  journal) ; les autres gardent le chemin synchrone.
- Mesures hors AE sur `particules_vent.riv` : rejeu depuis 0 jusqu'à 3 s = 0,6 s au lieu de 2,2 s, et ce qui reste
  (l'avance de la simulation) s'interrompt. Images identiques au chemin direct sur 10 fichiers (particules, globe de
  production, juice, ball_test, scripts, canvas_game, shaders) ; 40 retours en arrière enchaînés sans erreur.
- `rv_frame --pause s` (repos entre deux rendus, le temps que l'instance se prépare) et `--no-png`.
- Non fait : compilation native du Luau (gain estimé ≈ 20 % en lecture, mais il faut modifier rive-runtime et
  exécuter du code généré dans le processus d'AE).

## Points de reprise en arrière-plan (06/12, soir)

Journal d'AE après le correctif précédent : l'instance prête d'avance sert bien, mais un saut dans la timeline coûtait
encore le rattrapage de la simulation (`particules_vent` : environ 5 s simulées par seconde, soit 3 à 4 s pour un saut
vers 18-22 s), et le cache d'AE qui remonte le temps relançait un rejeu depuis 0 toutes les 48 images.
- Une instance ne se clone pas : chaque point de reprise est une instance à part, réimportée et avancée depuis 0 avec
  les valeurs en cours, par des fils d'arrière-plan (jusqu'à 4, sans contexte de rendu lié comme l'instance à 0).
- Déclenché seulement quand un rattrapage mesuré est lent (plus de 0,25 s pour plus de 0,5 s simulée). L'espacement
  est fixé une fois (environ 0,4 s de rattrapage, entre 1 et 10 s), doublé tant qu'il en faudrait plus de 12 jusqu'au
  point le plus lointain demandé. Ordre : celui juste avant la tête de lecture, puis les autres.
- `pick` adopte le point de reprise le plus proche avant `t` s'il fait gagner plus que la demi-distance d'un pas ;
  sa place est refaite ensuite. En Live edit, un point fait avec d'autres valeurs sert quand même ; sinon il faut
  les mêmes valeurs. Ceux des valeurs précédentes restent jusqu'à ce que leur remplaçant soit prêt, et rien n'est
  refait tant que les valeurs bougent (0,4 s de repos).
- Mesures hors AE, 480×270 : saut dans la timeline 40 à 420 ms une fois les points prêts (2 à 4 s avant) ; modif puis
  sauts 130 à 800 ms ; 60 sauts au hasard sans pause : 0,47 s en moyenne ; images identiques au rejeu direct (10
  fichiers, et rejeu strict avec `density=0.5`) ; mémoire au pic 240 à 425 Mo.
- Reste incompressible : le premier rendu à l'ouverture (init du script + rattrapage jusqu'à la tête de lecture) et
  le premier saut fait avant que les points soient prêts (quelques secondes après l'ouverture ou un changement de
  valeurs en mode strict).
- `rv_frame --jump t` : temps rendus après les `--edit`, avec les valeurs modifiées.

## Points de reprise : deux exemplaires, fils en priorité basse (06/12, 18 h 45)

Journal d'AE avec les points de reprise : 14 adoptions, rendu lent médian 0,5 s (2 à 4 s avant). Reste : adopter un
point le consomme, et le cache d'AE qui remonte le temps (un bond de 48 images toutes les 0,5 s) les prenait plus vite
qu'ils ne se refont (5 à 6 s pour un point vers 20 s) : au bout de quelques bonds, départ d'un point lointain (1,3 à
1,9 s).
- Chaque point de reprise est préparé en deux exemplaires (les premiers d'abord, les seconds ensuite).
- Fils d'arrière-plan : 5 au plus, en priorité basse (QoS utility sur macOS, BELOW_NORMAL sur Windows). Essai à 8 fils
  en priorité normale : le rendu demandé ralentissait de moitié, abandonné.
- Un bond en arrière de 48 images rend aussi ces 48 images (gardées pour AE) : 0,2 à 0,6 s par bond est donc le débit
  normal, pas une attente.
- Mesures hors AE : remontée de 22 s à 0 par bonds, 0,42 s par bond en moyenne ; 60 sauts au hasard sans pause 0,44 s
  en moyenne ; images identiques au rejeu direct sur 10 fichiers ; mémoire au pic 480 à 660 Mo.

## Panneau « Rive Player Live » (06/12, 19 h 30)

Constat après les points de reprise : le plugin plafonne, parce qu'AE demande des images à n'importe quel temps et
qu'une simulation scriptée ne sait qu'avancer. Le panneau contourne le problème : il lit le `.riv` en continu, comme le
viewer Rive, donc régler un paramètre y est toujours temps réel.
- `panel/` : extension CEP (HTML + runtime web Rive `@rive-app/webgl2` 2.57.1 dans `panel/lib/`, non versionné sur
  GitHub, récupéré par `panel/install.sh`). Menu Fenêtre > Extensions > Rive Player Live.
- **From layer** : lit la source, l'artboard et les valeurs de l'effet Rive Player du calque sélectionné (sinon du
  premier calque de la comp qui en a un) et les prend comme valeurs de départ. **Open…** : un `.riv` quelconque.
- Champs numériques à la façon d'AE : glisser pour changer (Maj ×10, Alt ×0,1), clic pour saisir, flèches haut/bas.
  Booléens, couleurs, enums et triggers gérés. La colonne de gauche donne le paramètre de l'effet (N1…N12, B1…B6,
  C1…C4) ; « — » = propriété sans paramètre libre dans l'effet, réglable en preview seulement.
- **Send to effect** : écrit les valeurs dans l'effet (une clé au temps courant si « as keyframes » est coché ou si
  le paramètre a déjà des clés). « auto » envoie à chaque changement (AE rend à chaque fois : plus lent).
- **Restart** : repart de 0 avec les valeurs en cours. Espace : lecture / pause.
- `panel/jsx/host.jsx` : pont ExtendScript, jamais de dialogue, renvoie `ERR:…` ; les 22 emplacements du View Model
  sont repérés comme les 22 derniers paramètres à valeur de l'effet, pas par index fixe.
- Vérifié dans un navigateur sur `particules_vent.riv` : le runtime web exécute le script Luau, mêmes propriétés et
  même ordre que le plugin, 25-27 i/s à densité 1 et 60 i/s à densité 0,25, valeurs gardées après Restart.
- **Pas encore vérifié dans AE** : chargement du wasm dans le panneau, From layer et Send to effect.
- Limites : le panneau montre le Rive seul, pas la comp ; pas de calage sur le temps d'AE (il faudrait sauter dans le
  temps) ; un dossier projet Rive CLI ne se lit pas, seulement un `.riv` ; le rendu web peut différer un peu du
  rendu du plugin.

## Fenêtre native de preview `rv_live` (06/12, 19 h 15)

Premier essai du panneau dans AE : saccadé. Le Chromium d'AE (CEP 12 = Chrome 99) fait tourner WebGL par un vieux
chemin OpenGL, son processus graphique saturait (80 à 130 % d'un cœur) alors que le script n'en prenait que 30 à 40 %.
- `tools/rv_live.mm` (macOS) : fenêtre flottante qui lit le `.riv` en continu avec le moteur du plugin (`rvcore`),
  sans jamais sauter dans le temps. Installée dans `~/Library/Application Support/RivePlayer/rv_live` par
  `panel/install.sh`, construite par `build.sh`.
- Dans AE, le panneau ne dessine plus rien : il garde les curseurs, From layer et Send to effect, et pilote la
  fenêtre par deux fichiers du dossier de support. `live.tsv` (écrit par le panneau) : fichier, artboard, lecture,
  compteur de redémarrage, résolution, valeurs. `live-state.tsv` (écrit par la fenêtre) : propriétés du View Model,
  débit d'images, temps, erreur.
- La fenêtre est lancée par `rvlLaunch()` (ExtendScript, `system.callSystem`), une seule à la fois (verrou), et se
  ferme quand le panneau se ferme ou ne donne plus signe de vie pendant 20 s.
- Hors AE (page ouverte dans un navigateur), le panneau garde le rendu par le runtime web.
- Mesuré hors AE sur `particules_vent.riv`, AE tournant à côté : 32 i/s à densité 1 (pleine ou demi-résolution),
  52 i/s à densité 0,5, 56 i/s à densité 0,25. Banc d'essai : serveur local qui imite les objets CEP, From layer →
  fenêtre ouverte, valeurs reprises, modification d'un champ appliquée, chaîne envoyée à `rvlWrite` correcte.
- **Pas encore vérifié dans AE** : `rvlLaunch` (lancement depuis ExtendScript), `rvlRead`, `rvlWrite`.
- Enums et triggers : seulement dans le rendu web ; la fenêtre native prend nombres, booléens et couleurs.

Retour d'usage (06/12, 19 h 20) : le panneau marche dans AE avec la fenêtre native, mais le glisser sur le champ
numérique était très dur à utiliser (pas calculé sur la valeur courante : trop grossier pour les valeurs entre 0 et 1,
et cible étroite). Remplacé par un vrai curseur par nombre, plus le champ. L'étendue du curseur est déduite de la
valeur par défaut (0 à 1 pour les petites valeurs, 0 à deux fois le défaut sinon, -10 à 10 pour un défaut nul) et
s'élargit quand on saisit ou glisse au-delà. Glisser sur le nom ou le champ : toute l'étendue en 300 px, Maj ×10,
Alt ou Cmd ×0,1. Double-clic sur le curseur : retour à la valeur par défaut.

## Paquet d'installation macOS (06/12, 19 h 30)

`./build.sh dist` assemble `RivePlayer-macos-arm64.zip` : `RivePlayer.plugin`, `panel/` (avec le runtime web),
`rv_live`, `install.command` (source : `tools/install_macos.command`) et `README.txt` (`tools/dist_readme.txt`).
L'installateur refuse de tourner si AE est ouvert, installe le panneau et `rv_live` pour l'utilisateur, copie l'effet
dans chaque dossier Plug-Ins d'After Effects inscriptible (sinon dit où le copier), active le mode debug CEP et retire
la quarantaine des fichiers qu'il installe (paquet non signé Developer ID). Essayé dans un dossier jetable, pas sur
une machine vierge. Si `rv_live` manque (ou sous Windows), le panneau dessine lui-même avec le runtime web.
