# NolekStore

Mes homebrews Switch, installables directement depuis la console avec **NolekStore** (plus besoin de brancher la Switch).

## Installation (une seule fois)

1. Copie [`apps/NolekStore/NolekStore.nro`](apps/NolekStore/NolekStore.nro) dans `sdmc:/switch/NolekStore/` sur la carte SD
   (ou envoie-le avec `nxlink -a <ip-switch> NolekStore.nro` depuis le Netloader du menu Homebrew, touche Y).
2. Lance NolekStore depuis le menu Homebrew. Ensuite il se met à jour tout seul via sa propre fiche.

## Commandes sur la Switch

| Touche | Action |
| --- | --- |
| Croix / stick | Choisir une appli (ou touche l'écran) |
| L / R | Onglets : Toutes, Installées, Mises à jour |
| A | Installer ou mettre à jour |
| X | Désinstaller (avec confirmation) |
| Y | Actualiser le catalogue |
| B | Annuler un téléchargement |
| + | Quitter |

## Ajouter une appli

1. Crée un dossier `apps/<NomDeLAppli>/` et mets-y le `.nro`.
2. Pousse sur `main` (ou dépose le fichier via l'interface web de GitHub).
3. Le workflow **Catalogue** régénère `catalog.json` tout seul. Sur la Switch : Y pour actualiser.

Règles d'installation :

- `apps/<id>/fichier` → `sdmc:/switch/<id>/fichier`
- `apps/<id>/sd/chemin/fichier` → `sdmc:/chemin/fichier` (pour les sysmodules, configs, overlays…)
- `apps/<id>/icon.jpg` (facultatif) : icône affichée dans le store ; sinon celle du `.nro` est utilisée.
- `apps/<id>/info.json` (facultatif) : `name`, `author`, `version`, `category`, `description`.
  Sans ces champs, le nom, l'auteur et la version sont lus dans le `.nro`.

## Code source

- `src/NolekStore/` : l'installateur (libnx, SDL2, curl, jansson)
- `src/HomeLED/` : allume en permanence la LED du bouton HOME (Switch Lite, Joy-Con droit, manette Pro)
- `src/HomeLED-sys/` : module système de la Switch Lite (LED sur GPIO 0x35000065), installé avec HomeLED

Compilation (devkitPro) : `tools/build.sh <appli>` compile et copie le `.nro` dans `apps/<appli>/`.
