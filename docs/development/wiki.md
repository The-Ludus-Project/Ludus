# Ludus Wiki: development and publication

Ludus Wiki renders the Markdown documentation in `docs/`: tutorials/how-to
guides, engineering designs, decisions, evidence and references. Each document
has one editable source shared by the website and offline readers. The expected project-site address is
`https://the-ludus-project.github.io/Ludus/` once Pages deploys successfully.

## Source and tooling

Agents and contributors must follow the [one-source publication rule](../../AGENTS.md#one-documentation-source-online-and-offline).
Before creating a public page, find and update its existing owner. New pages
need a distinct reader purpose and belong in `docs/`, where the generated index,
wiki publication and search include them. Task navigation may promote that
same source. Keep compatibility pages as short links and private notes outside
this tree; do not maintain separate wiki summaries of engineering contracts.

- `docs/`: canonical authored Markdown and local documentation assets.
- `docs/wiki/`: task guides, learning paths and small site assets within that tree.
- `docs/README.md`: generated portable navigation to every authored document.
- `mkdocs.yml`: explicit navigation, theme, search and strict validation.
- `docs/wiki-requirements.txt`: pinned documentation dependencies.
- `scripts/check-wiki`: generated artifact/source-link checks.
- `scripts/check-docs`: local index and portable documentation-link checks.
- `scripts/package-docs`: checked Markdown/HTML offline bundle; no downloads.
- `scripts/python/wiki_docs_hook.py`: render the source tree and record source/output hashes.
- `out/wiki/`: ignored build output and the sole Pages artifact root.

MkDocs/Material are documentation-only Python dependencies. They do not enter
the native tooling venv, Conan recipe, engine modules or installed SDK. System
fonts and local search avoid a runtime dependency on external font/search APIs.
The maintained Material layout supplies navigation, responsive behavior,
light/dark reading, code-copy controls and source-edit links. Small stylesheet
overrides establish a professional reading surface without choosing the final
editor art direction.

## Preview locally

No native build or Qt installation is needed. From the repository root, install
the pinned documentation tools once per checkout (Linux or macOS):

```bash
python3 -m venv out/wiki-venv
out/wiki-venv/bin/python -m pip install -r docs/wiki-requirements.txt
```

The commands below use the venv directly. For an optional live preview, run
`out/wiki-venv/bin/python -m mkdocs serve`, open the printed URL and stop the
server with Ctrl+C before building. Preview reuses existing API pages.

## Build and check

After [setup](#preview-locally), run this from the repository root after each
saved Markdown edit, including review fixes:

```bash
out/wiki-venv/bin/python scripts/check-docs
```

Expect exit code 0 and `Canonical index, Markdown links, README owners and setup
examples passed.` For a missing target, check the path relative to the named
source file. For a missing anchor, check the destination heading or explicit ID.
Fix the link and repeat the command. If the index is stale, [regenerate and
review it](#author-once).

Before review, also check the rendered site and run both regression suites:

```bash
out/wiki-venv/bin/python -m mkdocs build --strict
out/wiki-venv/bin/python scripts/build-api --bootstrap
out/wiki-venv/bin/python scripts/check-wiki --documentation-only
out/wiki-venv/bin/python -m unittest discover -s scripts/python -p test_docs.py -v
out/wiki-venv/bin/python -m unittest discover -s scripts/python -p test_wiki.py -v
```

`--documentation-only` omits the browser editor. The site still links to the
generated API reference. If `../api/index.html` is missing, run `build-api`
after MkDocs and repeat the site check. See [API documentation](api-reference.md)
for supported bootstrap hosts and the pinned `--doxygen` alternative.
Expect the wiki check to report source parity and search destinations passed,
and both suites to report `OK`. [Package the checked site](#offline-reading)
when you need an offline bundle.

For the complete application/site artifact, follow [the browser editor build](browser-editor.md)
and run `scripts/check-wiki` after adding its validated payload. Publication does
that full check in CI.

## Deployment contract

Pull requests targeting `develop` run the public API and documentation checks in
`.github/workflows/wiki.yml`. Browser editor compilation, playable sample journeys
and complete website packaging run when the batch coordinator calls that workflow
with its frozen candidate SHA. The full build runs strict Markdown/anchor checks,
validates local rendered links, assets, repository source targets and the search
index, then uploads `out/wiki`.

After every required batch suite succeeds and the tested commit advances `main`,
the coordinator publishes the already validated Pages artifact. A push to `main`
does not start another wiki build. Manual dispatch of **Ludus Wiki** on `main`
remains available to rebuild and publish the current stable documentation.
See [Continuous integration](continuous-integration.md) for batch activation,
promotion and recovery.

Build jobs have read-only repository permissions; Pages/OIDC write permissions
belong only to deployment. Actions are pinned to verified official release
commits. Superseded PR runs can cancel; production runs are serialized without
cancelling an active deployment.

The artifact renders every authored Markdown document directly. Engineering
documents appear under `engineering/`, existing guide URLs stay stable, and
the **All documents** index links to both. MkDocs edit links point to each
canonical source. `api-main.md` is a Doxygen input, rendered by the API generator;
the Doxygen configuration, coverage baseline and Python requirements are not
reader pages. These exclusions are tooling inputs, not alternative documentation.
Keep private material and local reference PDFs outside `docs/`.

The workflow also uploads `ludus-docs-offline.zip` as the **ludus-docs-offline**
Actions artifact. It contains the same sources, documentation assets and checked
HTML site. It omits the separate browser editor executable payload.

## First publication

1. Set repository **Settings → Pages → Source → GitHub Actions**.
2. Leave Custom domain blank and enable Enforce HTTPS when available.
3. Restrict the `github-pages` environment's deployment branches to `main`.
4. Accept reviewed wiki changes into `develop` and let the batch validate and
   promote them. Alternatively, manually run **Ludus Wiki** on `main` to publish
   the current stable documentation.
5. Confirm both build and deployment succeed. Use the deployment job's returned
   URL; a local build or uploaded artifact alone does not prove publication.

Pages publication uses GitHub Actions' built-in credential. Batch source promotion
uses the App configured in [Continuous integration](continuous-integration.md#activate-the-process-once).
Publication depends on Pages being enabled for the repository and the account's
plan/permissions. `configure-pages` does not silently enable repository settings.
If a custom domain is added later, update `site_url`, configure/verify its DNS in
Pages and rerun the workflow so canonical metadata matches.

## Checks and maintenance

The [public SDK reference](api-reference.md) is extracted with pinned Doxygen
after the first MkDocs build, then rendered from XML through the same MkDocs
theme into `out/wiki/api/` before combined validation/upload. Guides and API
symbols share the navigation, light/dark mode and local search index.
The API coverage gate tracks legacy gaps and rejects new undocumented symbols.

The HTML checker understands the `/Ludus/` project path and rejects missing local
assets/anchors, escapes outside the site, unexpected symlinks and a missing/empty
search index or unindexed content page. It also checks GitHub `blob/tree/edit/main`
links against the local checkout. External pages and GitHub-rendered source
anchors are not crawled.
Browser acceptance should cover navigation, a useful search, keyboard focus,
light/dark modes and a narrow viewport under the project-site base path.

For a local documentation build without the browser editor, follow
[Build and check](#build-and-check) to generate the API pages and run the
site check with the documentation venv.

The build writes `documentation-sources.json`, mapping every authored document
to its rendered page with SHA-256 hashes of both files. The checker rejects
missing pages, duplicate mappings, changed sources and altered outputs. A build
is tied to its checkout, not silently compared to a newer online revision.

Update guides when shared CLI/Editor behavior changes. Requirements are pinned
including transitive packages; dependency updates are reviewed separately and
must rebuild/check/preview the site and refresh the copied theme/icon notices in
`docs/wiki/assets/` from the installed distribution. Code examples should be
checked against current command help, and design/evidence claims should retain
their stated scope.

## Author once

Lead with the reader's goal and supported environment. Give working steps, the
expected result, a recovery path and links to the owner of deeper contracts.
Module, sample and tool READMEs are short links to their documentation owners
under `docs/`; their instructions are published and bundled from those files.
`check-docs` rejects separate README guides, broken local links/anchors and setup
examples that the actual launcher grammar rejects, without running setup.
The document index groups usage guides, designs, decisions, reviews, plans and
validation records so readers can distinguish instructions from historical scope.

On the home page and getting-started pages, say what a feature does instead of
using an internal name such as RT1. When the Editor shows an internal name or
acronym, define it in the [glossary](../wiki/learn/glossary.md).


Find and update the existing document that owns a topic. Guides may lead readers
to detailed design contracts; link to those contracts instead of repeating them.
Do not create a separate wiki version of a document already in `docs/`. The
site renders its complete content and indexes it in the same search as guides.

Use relative `.md` links within `docs/`, including links between `docs/wiki/`
and `docs/architecture/` or `docs/development/`. Keep essential images local.
Markdown must remain understandable without a build, custom include syntax,
network access or a reader-specific plugin. Site styling, metadata and optional
diagrams may enhance it without becoming the only explanation. Repository code
links outside `docs/` become GitHub source links during rendering; offline code
reading requires the engine checkout. External papers remain citations.

After adding, deleting or renaming a page, run:

```bash
out/wiki-venv/bin/python scripts/check-docs --fix-index
```

Commit the updated navigation index alongside the source. CI checks the index,
strict Markdown/anchor validation and source/output coverage; it does not ask
contributors to maintain synchronized copies of prose.

### Help readers find their place

- When a guide has many sections, follow its opening with a short table from task to
  section. Put milestone names, stage history and acceptance evidence after the tasks.
- In a design document, say near the top which behavior has shipped and which is
  pending, and link the open issue. Update that status in the change that ships the
  behavior, and remove words such as *future* and *proposed* from what now exists.

Adapted from "Go from overview to more specific" and "Capture different versions" in
Pencil & Paper's
[UX Design Documentation Guide](https://www.pencilandpaper.io/articles/ux-design-documentation-guide)
(August 1, 2023). The guide warns that readers can mistake future plans for current
scope. Ludus had the reverse: shipped features were still described as future.

## Offline reading

For raw documentation, obtain the repository or extract the documentation
bundle once. Open `docs/README.md` with any text/Markdown editor. VS Code can
preview it; Obsidian can open `docs/` as a vault. Relative document links and
images remain within that tree. Neither reading nor local search in an editor
requires the documentation build tools.

For the same browser presentation and search, extract the checked bundle and
serve its `site/` directory with Python's standard library:

```bash
python3 -m http.server 8000 --bind 127.0.0.1 --directory site
# Windows: py -m http.server 8000 --bind 127.0.0.1 --directory site
```

Open `http://localhost:8000/`. This uses no internet, dependency installation or
documentation generation. Search, styles and fonts are local. A local server is
needed for browser search; opening the directory through `file://` is not a
supported reading mode. External citations, GitHub actions and the browser
editor launcher retain their online destinations.

To create a bundle from an already built/checked checkout:

```bash
out/wiki-venv/bin/python scripts/package-docs
```

The command verifies source parity and links before writing
`out/ludus-docs-offline.zip`; it does not build or download anything. The
application launcher is replaced with a small link to the hosted editor;
authored documentation pages remain identical to the checked site. Initial
tool installation and `build-api --bootstrap` need internet unless tools and
dependencies have already been supplied. A transferred prebuilt bundle needs
neither. API contracts are extracted from header comments into the same site;
the Markdown sources remain the authored prose, not a second API inventory.

## Research follow-up after initial implementation

**Status: planned.** Complete the initial Ludus design and architecture
implementation before starting this improvement phase. Use the canonical
Markdown, generated API reference, website and offline bundle as the baseline
for evaluating changes. New features still ship their required API comments
and authored documentation in the same change.

### Conferences and journals to follow

The order below reflects relevance to Ludus, rather than a ranking of venues.
Start with practical documentation workflows and information design, then use
systems and empirical research to investigate problems found in our baseline.

| Resource | Type | Focus for Ludus |
| --- | --- | --- |
| [Write the Docs](https://www.writethedocs.org/conf/) | Practitioner conference | Documentation workflows, automated checks, contributor experience and usability. The community's [Docs as Code](https://www.writethedocs.org/guide/docs-as-code/) and [Testing your documentation](https://www.writethedocs.org/guide/tools/testing/) guides are starting points. |
| [ACM SIGDOC](https://sigdoc.acm.org/) | Research conference | Information architecture, technical communication, accessibility and usability studies; investigate how contributors find and understand guides. |
| [ACM Symposium on Document Engineering (DocEng)](https://www.sigweb.org/doceng/) | Research conference | Document creation, processing, management and maintenance; look for ideas applicable to preserving content across publishing outputs. |
| [IEEE/ACM International Conference on Program Comprehension (ICPC)](https://conf.researchr.org/home/icpc-2026) | Research conference | Developer comprehension and supporting tools; investigate API discoverability and navigation between contracts and usage scenarios. |
| [Empirical Software Engineering](https://link.springer.com/journal/10664/aims-and-scope) | Journal | Empirical evaluation of software engineering practices; use relevant studies to design measurements of documentation effectiveness. |
| [IEEE Transactions on Professional Communication](https://procomm.ieee.org/transactions-of-professional-communication/) | Journal | Applied research on technical communication and information design; investigate clearer explanations and task instructions. |

These are reading resources for the follow-up, not commitments to attend an
event, adopt a tool or implement every recommendation. The ICPC link identifies
the 2026 edition; consult the relevant edition when beginning the review.

### Initial reading

Thanks to **Gias Uddin and Martin P. Robillard**, ["How API Documentation
Fails"](https://www.cs.mcgill.ca/~martin/papers/ieeesw2015.pdf), *IEEE Software*,
32(4), pp. 68-75, July/August 2015,
[DOI: 10.1109/MS.2014.80](https://doi.org/10.1109/MS.2014.80).
Their surveys identify ambiguity, incompleteness and incorrectness as the
most serious documentation problems. Use those categories to investigate
whether Ludus's contracts and explained examples answer readers' questions.
This informs the proposed review, not a claim of measured Ludus usability.

Thanks to **Martin P. Robillard and Robert DeLine**, ["A Field Study of API
Learning Obstacles"](https://link.springer.com/article/10.1007/s10664-010-9150-8),
*Empirical Software Engineering*, 16(6), pp. 703-732, 2011,
[DOI: 10.1007/s10664-010-9150-8](https://doi.org/10.1007/s10664-010-9150-8).
The study identifies API intent, examples, mappings to usage scenarios, ease
of finding relevant API information, and presentation as important factors.
Use it to evaluate connections between the [API reference](api-reference.md)
and task guides.

### Evaluation and subsequent changes

1. Record the implemented baseline's repository revision and checked site/bundle.
   Choose a small, repeatable set of contributor tasks: locate applicable API
   ownership, lifetime, threading and failure contracts; complete a setup guide;
   and find the architecture document that owns a detailed contract.
2. Read the resources above and record candidate improvements with their source,
   the reader problem they address and the expected benefit. Distinguish a
   source's findings from our proposed application to Ludus.
3. Evaluate the tasks with contributors unfamiliar with the selected workflow.
   Record task completion, time to find a correct answer and misunderstood or
   missing information. Cover the website, raw Markdown and locally served
   offline HTML; report differences between those reading modes and the limits
   of a small evaluation.
4. Prioritize observed problems and implement focused, separately reviewed
   changes. Repeat the affected tasks and documentation checks to compare with
   the baseline. Keep canonical prose and API comments as the owners of their
   contracts, and preserve online/offline source parity.

Record findings and decisions in this documentation owner when the follow-up
begins. Select improvements from the evidence gathered at that point; this
plan does not report a completed review or benchmark result.

## Site credits


The documentation layout uses [Material for MkDocs](https://squidfunk.github.io/mkdocs-material/)
by Martin Donath. The distributed theme retains its
[MIT license](../wiki/assets/material-license.txt), the
[Material Design icon notice](../wiki/assets/material-icons-license.txt), and the
[Font Awesome notices](../wiki/assets/fontawesome-license.txt). Generated JavaScript
and source maps retain their upstream notices. The Ludus mark and small theme
overrides are authored in this repository.

## Consulted implementation references

Thanks to **Martin Donath / Material for MkDocs**, [Getting started](https://squidfunk.github.io/mkdocs-material/getting-started/),
[Setting up site search](https://squidfunk.github.io/mkdocs-material/setup/setting-up-site-search/),
[Changing the fonts](https://squidfunk.github.io/mkdocs-material/setup/changing-the-fonts/)
and [Customization](https://squidfunk.github.io/mkdocs-material/customization/):
we use its maintained Markdown theme, local index, documented system-font option
and a small variable-based stylesheet; no theme implementation was copied.
Thanks to **MkDocs**, [Configuration: validation](https://www.mkdocs.org/user-guide/configuration/#validation),
for strict document/anchor diagnostics.
Thanks to **the Python-Markdown authors**, [Extension API: Treeprocessors](https://python-markdown.github.io/extensions/api/#treeprocessors),
for resolving parsed repository/reference links without rewriting examples or
document prose. Private reference copies retain their citation labels in the
site; the original source Markdown can still open those copies in a local checkout.
Thanks to **GitHub**, [Using custom workflows with GitHub Pages](https://docs.github.com/en/pages/getting-started-with-github-pages/using-custom-workflows-with-github-pages),
for the separate artifact/deployment contract adapted by the workflow.
