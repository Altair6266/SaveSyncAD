# GitHub: sources, VPK builds and Dropbox sign-in page

## Upload the sources

Extract `vita-savexfer-0.65.tar.gz` and put the **contents** of `vita-savexfer/`
at the repository root. You should see `app/`, `src/`, `tools/`, `README.md`,
`.gitignore` and `.github/` there. Uploading only the TAR.GZ does not activate
workflows. Include the hidden `.github/` and `.gitignore` files when uploading.

Keep `LICENSE`, the catalog attribution and `docs/VitaHomebrewDB-LICENSE.txt`.
The project is GPL-3.0-or-later; the catalog snapshot has its own MIT notice.
The separate `dev-debug` archive is for local development and is not needed in Git.
Do not add your `dropbox.ini`, logs, real save files or generated build directories.
The Dropbox App key in the HTML is a public client identifier, not a private token.

## Build a VPK without Docker

The included `.github/workflows/build-vpk.yml` installs VitaSDK directly on an
Ubuntu 24.04 runner. It selects the `2026.08` channel, installs `libvita2d` and
OpenSSL-backed `curl` with their dependencies, runs CMake and checks the VPK's
required files and ZIP integrity. It does not sign in to Dropbox and needs no
Dropbox credentials or manually configured GitHub secrets.

1. Commit the sources to `main` or `master`. Relevant code changes trigger a build;
   pull requests are also built.
2. For a manual build, open **Actions > Build VPK > Run workflow**. The workflow
   file must first be present on the repository's default branch.
3. When the run succeeds, open it and download **SaveSyncAD-vpk-<run number>**
   under **Artifacts**. Sign in to GitHub to download the artifact, then extract
   `savesyncad.vpk` from the downloaded artifact ZIP.

Artifacts are retained for 14 days in this workflow. For GitHub Releases, push a version tag such as `v0.65`.
The tagged build creates a release or updates its savesyncad.vpk asset. A successful
build still needs installation and testing on a Vita. The SDK channel can receive
package updates, so this configuration does not promise identical binary hashes
across runs. The workflow has not yet been executed in the user's repository.

References: [VitaSDK installation](https://vitasdk.org/),
[vdpm](https://github.com/vitasdk/vdpm),
[downloading workflow artifacts](https://docs.github.com/en/actions/how-tos/manage-workflow-runs/download-workflow-artifacts).

## Publish the HTML using GitHub Pages

The included `.github/workflows/pages.yml` publishes only
`tools/dropbox_setup.html`, copied to the site's `index.html`.

1. Open the repository's **Settings > Pages**.
2. Under **Build and deployment**, set **Source** to **GitHub Actions**.
3. Open **Actions > Publish Dropbox setup page > Run workflow**, select the
   default branch and start it. Allow that branch in the `github-pages`
   environment if deployment protection rules require it.
4. The successful deployment shows the site URL, normally
   `https://USERNAME.github.io/REPOSITORY/`. Use the URL GitHub displays.

Run the Pages workflow again after changing the HTML to publish the update.
The VPK build and page publication are independent; neither needs Docker.
GitHub Pages is available for public repositories on GitHub Free; availability
for private repositories depends on the account plan.

The page performs OAuth PKCE in the visitor's browser and sends authorization
requests to Dropbox. Its public App key can remain in the published HTML. The
generated `dropbox.ini` is downloaded locally; never upload it to the repository
or the site. This page uses the existing code-copy flow without a redirect URI,
so hosting the same HTML does not require adding a Pages redirect URL in Dropbox.
Test one complete sign-in after deployment; the offline check does not test live
OAuth, the Dropbox app's access restrictions or the deployed browser environment.

References: [Pages publishing source](https://docs.github.com/en/pages/getting-started-with-github-pages/configuring-a-publishing-source-for-your-github-pages-site),
[Pages custom workflows](https://docs.github.com/en/pages/getting-started-with-github-pages/using-custom-workflows-with-github-pages).
