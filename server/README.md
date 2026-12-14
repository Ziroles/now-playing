# Serveur Now Playing

Petit service FastAPI qui lit ce que tu écoutes sur Spotify et le sert à l'écran ESP32.

| Route | Accès | Rôle |
|---|---|---|
| `GET /now-playing` | clé API (`Authorization: Bearer …`) | JSON du morceau en cours |
| `GET /cover/<id>.jpg` | clé API | pochette 136×136 en JPEG baseline |
| `GET /login`, `/callback` | mot de passe admin (navigateur) | connexion à ton compte Spotify |
| tout le reste | — | 404 |

Après 10 échecs d'authentification en 15 min, une IP est bloquée 15 min (réponse 429).
L'IP vient de l'en-tête `CF-Connecting-IP` posé par Cloudflare. Au-delà de 100 échecs en 15 min toutes IP
confondues (attaque), tout essai faux reçoit 429 le temps que ça passe ; la bonne clé API passe toujours,
mais `/login` refuse tout, même le bon mot de passe admin.

## 1. Créer l'app Spotify

1. Va sur <https://developer.spotify.com/dashboard> et connecte-toi avec ton compte Spotify (Premium).
2. **Create app** :
   - *App name* : `Now Playing` (ce que tu veux), *App description* : ce que tu veux ;
   - *Redirect URI* : `https://music.grdr.fr/callback` (exactement, sans `/` final), puis **Add** ;
   - *Which API/SDKs* : coche **Web API** ;
   - accepte les conditions, **Save**.
3. Dans l'app, **Settings** : note le **Client ID**, clique **View client secret** et note le **Client secret**.
4. Onglet **User Management** : si ton compte n'y est pas, ajoute-le (nom + e-mail de ton compte Spotify).
   En mode développement, seuls les comptes listés ici peuvent utiliser l'app.

## 2. Générer la clé API et le mot de passe admin

Sur ton PC :

```sh
python3 -c "import secrets; print('API_KEY=' + secrets.token_urlsafe(48))"
python3 -c "import secrets; print('ADMIN_PASSWORD=' + secrets.token_urlsafe(24))"
```

Range les deux valeurs dans ton gestionnaire de mots de passe. La clé API ira aussi dans le firmware
(`firmware/include/secrets.h`), le mot de passe admin ne sert qu'à `/login`.
Ne les mets jamais dans le dépôt Git.

## 3. Déployer dans Dokploy

Le dépôt est sur GitHub : `git@github.com:Ziroles/now-playing.git`, branche `main`.

### 3a. Relier GitHub à Dokploy (une seule fois, pour tous tes projets)

Si tes autres apps se déploient déjà depuis GitHub, c'est fait : passe à 3b et vérifie seulement que l'app
GitHub de Dokploy a accès au dépôt `now-playing` (sur GitHub : *Settings → Applications → Installed GitHub Apps*
→ ton app Dokploy → *Configure* → *Repository access*).

Sinon, dans Dokploy :
1. Menu **Git** → **Github** → **Create Github App** (nom unique, par ex. `dokploy-grdr`) → **Create Github App**.
2. Tu reviens dans **Git** : **Install** → choisis *Only select repositories* → `now-playing` → **Install & Authorize**.

Une app GitHub vaut mieux qu'une clé SSH : GitHub prévient Dokploy à chaque push, sans webhook à configurer.

### 3b. Créer le service

1. Dans ton projet Dokploy : **Create Service → Compose**.
   - *Compose Type* : **Docker Compose** (pas *Stack* : le mode Stack ne sait pas construire l'image).
2. Onglet **General** :
   - *Provider* : **Github**, ton app GitHub, le dépôt `now-playing`, la branche `main` ;
   - *Compose Path* : `./server/docker-compose.yml` ;
   - *Watch Paths* : `server/**` (seuls les changements du serveur redéploient ; un commit du firmware, non) ;
   - **Auto Deploy** activé ;
   - **Save**.

Ensuite, chaque `git push` sur `main` qui touche `server/` reconstruit et redéploie l'app tout seul.
Le suivi est dans l'onglet **Deployments**.
3. Onglet **Environment** : colle, avec tes valeurs :

   ```
   SPOTIFY_CLIENT_ID=...
   SPOTIFY_CLIENT_SECRET=...
   API_KEY=...
   ADMIN_PASSWORD=...
   ```

   Dokploy écrit ces lignes dans un fichier `.env` à côté du compose ; le compose les transmet au conteneur.
   Si une variable manque, le déploiement s'arrête avec `set in Dokploy`.
4. Onglet **Domains → Add Domain** :
   - *Service* : `app` ;
   - *Host* : `music.grdr.fr`, *Path* : `/` ;
   - *Container Port* : `8000` ;
   - *HTTPS* et *Certificate* : **les mêmes réglages que tes autres apps** derrière le tunnel Cloudflare
     (en général HTTPS désactivé, Cloudflare s'occupe du certificat).
5. **Deploy** (le premier déploiement est manuel), puis regarde l'onglet **Logs** : tu dois voir `Uvicorn running on http://0.0.0.0:8000`.

Le compose n'ouvre aucun port sur le VPS : Traefik (Dokploy) joint le conteneur par le réseau `dokploy-network`.
Le refresh token Spotify est gardé dans le volume `music-data`.

## 4. Vérifier

```sh
curl -s https://music.grdr.fr/now-playing -H "Authorization: Bearer TA_CLE_API"
# attendu : {"state":"reauth","source":"spotify"}  (pas encore connecté à Spotify)
```

Une mauvaise clé donne `401`. Évite d'en enchaîner plus de 9 : au 10e échec ton IP est bloquée 15 min.

## 5. Connecter ton compte Spotify

1. Ouvre <https://music.grdr.fr/login> dans ton navigateur.
2. Le navigateur demande un identifiant et un mot de passe : identifiant au choix, mot de passe = `ADMIN_PASSWORD`.
3. Spotify demande ton accord, accepte : la page affiche « Spotify connected ».
4. Le `curl` de l'étape 4 renvoie maintenant `{"state":"idle",…}` ou le morceau en cours.

À refaire si l'écran affiche **Spotify login needed** (le refresh token expire au bout d'environ 6 mois,
ou si tu retires l'accès dans ton compte Spotify).

## Sécurité : Traefik ne doit être joignable que par le tunnel

Le blocage anti-force-brute se fie à l'en-tête `CF-Connecting-IP`, que Cloudflare remplit avec la vraie IP.
Si les ports 80/443 de Traefik sont aussi ouverts sur l'IP publique du VPS, quelqu'un peut contourner Cloudflare
et inventer cet en-tête. Vérifie depuis un autre réseau (4G par exemple) :

```sh
curl -m 5 -H "Host: music.grdr.fr" http://IP_PUBLIQUE_DU_VPS/now-playing
```

Un délai dépassé (timeout) est le bon résultat. Une réponse `401` veut dire que Traefik est exposé :
ferme les ports 80/443 dans le pare-feu du VPS (ou d'OVH), le tunnel n'en a pas besoin.

## Migration vers un autre VPS

Rien n'est propre à l'hôte : recrée l'app dans le nouveau Dokploy (étapes 3 à 5), avec les mêmes variables.
Pas besoin de copier le volume, refais simplement `/login`.

## En cas de souci

- **L'écran affiche « Invalid API key »** : la clé de `firmware/include/secrets.h` ne correspond pas à `API_KEY`.
- **403 ou page Cloudflare au lieu du JSON** : une règle Cloudflare (Bot Fight Mode, WAF) bloque l'ESP32.
  Ajoute une exception pour `music.grdr.fr`.
- **`/callback` répond « Invalid or expired state »** : recommence depuis `/login` (le lien est valable 10 min,
  une seule fois).

## Développement

```sh
python3 -m venv .venv && .venv/bin/pip install -r server/requirements.txt pytest
cd server && ../.venv/bin/python -m pytest
```
