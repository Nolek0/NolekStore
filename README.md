# NolekStore

Mes homebrews Switch, installables directement depuis la console avec **NolekStore** (plus besoin de brancher la Switch).

## Installation (une seule fois)

1. Copie [`apps/NolekStore/NolekStore.nro`](apps/NolekStore/NolekStore.nro) dans `sdmc:/switch/NolekStore/` sur la carte SD
   (ou envoie-le avec `nxlink -a <ip-switch> NolekStore.nro` depuis le Netloader du menu Homebrew, touche Y).
2. Lance NolekStore depuis le menu Homebrew. Ensuite il se met à jour tout seul via sa propre fiche.

## Commandes sur la Switch

| Touche | Action |
| --- | --- |
| Haut / Bas | Choisir une appli (Gauche / Droite : page) |
| A | Installer ou mettre à jour |
| X (deux fois) | Désinstaller |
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
- `apps/<id>/info.json` (facultatif) : `name`, `author`, `version`, `category`, `description`.
  Sans ces champs, le nom, l'auteur et la version sont lus dans le `.nro`.

## Code source

- `src/NolekStore/` : l'installateur (libnx, curl, jansson)
- `src/HomeLED/` : allume en permanence la LED du bouton HOME

Compilation (devkitPro, dans un chemin **sans espaces**) : `make -C src/<appli>`, puis copie le `.nro` dans `apps/<appli>/`.
