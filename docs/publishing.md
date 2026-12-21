# Publishing the repository

A checklist for the first push to a new GitHub repository. Some of it can only be done in
the repository settings: the workflow's own token cannot enable GitHub Pages or private
vulnerability reporting.

1. Create the repository on GitHub, empty: leave every "add a file" option unticked.
2. Push `main`. The `ci` workflow runs on the push. The `pages` workflow runs too, but its
   deploy job fails until Pages is enabled.
3. Settings > Pages > Build and deployment > Source: **GitHub Actions**.
4. Settings > Advanced Security (Code security on some accounts) > Private vulnerability
   reporting: **Enable**. SECURITY.md sends reports there.
5. Actions > pages > Run workflow on `main`, and check the site at the URL the deploy job
   prints.
6. Check that every `ci` job passed on that first push. The nightly run starts the next
   day at 03:17 UTC.

Before every push, `make leak-public` must pass on the tree that is about to go out.
