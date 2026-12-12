# Self-hosted GPU runner: environment checklist

> **Audience**: whoever maintains the machine that runs
> `.github/workflows/hardware.yml` (the `nimrtc-gpu-nvenc` runner).
>
> **Why this exists**: on 2026-12-11 the `hardware.yml` job hung in its
> first step on every run. Two of the causes were *machine state*, not
> repository code, so no code review could have caught them and a
> re-run could not have fixed them. This page records what that state
> has to be, so the next person (or the next machine) starts from a
> known-good baseline instead of re-diagnosing it.

---

## 1. The machine-level state that `hardware.yml` depends on

`hardware.yml` runs on a Windows workstation with an NVIDIA GPU. It
inherits whatever git and network configuration that machine has, and
three pieces of it are load-bearing:

| Piece | Where | What it must be |
|---|---|---|
| Host resolution | `%SystemRoot%\System32\drivers\etc\hosts` | **No stale pin for `github.com`.** |
| Runner git config | the file `GIT_CONFIG_GLOBAL` points at (see `C:\actions-runner\.env`) | The file must **exist** and carry the URL rewrite, `http.postBuffer`, and `protocol.file.allow`. |
| GPU driver | the machine | `nvidia-smi` reports a driver and the RTX GPU. |

### 1.1 `hosts` must not pin `github.com`

**Symptom.** Every `git fetch` of a `https://github.com/...` remote
waits ~21 s and then fails:

```
fatal: unable to access 'https://github.com/xiph/opus.git/':
       Failed to connect to github.com port 443 after 21073 ms
```

while `gh` (which talks to `api.github.com`) works fine.

**Cause.** A `hosts` entry pinned `github.com` to an IP that this
machine cannot reach. `api.github.com` was not pinned, so it resolved
normally and worked — which is exactly why "gh works but git does not"
is the fingerprint of this problem.

**Check.**

```powershell
# What hosts says vs. what DNS says:
Select-String -Path "$env:SystemRoot\System32\drivers\etc\hosts" -Pattern 'github'
Resolve-DnsName github.com -Type A | Select-Object -ExpandProperty IPAddress

# Is the resolved address actually reachable?
Test-NetConnection github.com -Port 443 -InformationLevel Quiet
```

If `hosts` names an address that `Test-NetConnection` cannot reach,
while the DNS answer can, the entry is stale.

**Fix.** Remove the `github.com` lines from `hosts` (keep the rest of
the file, e.g. any `turn.nimrtc.local` entry), then:

```powershell
ipconfig /flushdns
```

**Do not** edit `hosts` with a plain truncating write: if another
process holds the file open, a `Set-Content` can leave it at zero
bytes. Back it up first, write with `[IO.File]::WriteAllText`, and
check the size afterwards.

### 1.2 The runner's `GIT_CONFIG_GLOBAL` file must exist

`C:\actions-runner\.env` sets

```
GIT_CONFIG_GLOBAL=C:\actions-runner\_work\runner.gitconfig
```

When that file is **missing**, git silently falls back to the system
config and the per-job HOME, and the settings `.env` promises are gone:

- the account's `[url "git@github.com:"] insteadOf https://github.com/`
  is no longer counter-acted (a checkout would go over SSH, which the
  runner has no key for),
- `http.postBuffer` is not raised for the large vendored trees,
- `protocol.file.allow` is absent for the local-mirror submodule copy.

**Check.**

```powershell
Test-Path 'C:\actions-runner\_work\runner.gitconfig'
```

**Fix.** Recreate the file with the content `.env` documents:

```gitconfig
[url "https://github.com/"]
	insteadOf = git@github.com:
[http]
	postBuffer = 524288000
	version = HTTP/1.1
[protocol "file"]
	allow = always
```

Verify git reads it:

```powershell
$env:GIT_CONFIG_GLOBAL='C:\actions-runner\_work\runner.gitconfig'
git config --global --get url.https://github.com/.insteadOf   # git@github.com:
git config --global --get http.postBuffer                    # 524288000
git config --global --get protocol.file.allow                # always
```

The runner reads `.env` when it starts, so restart the runner after
changing it.

---

## 2. What is fixed in the workflow itself (so you do not re-fix it)

These were repository bugs and are fixed on `main`; if they reappear,
it is a regression, not a machine problem.

- **`Fetch the repository` no longer recurses into submodules.**
  `git fetch` defaults to `fetch.recurseSubmodules=on-demand`, and on
  this runner `.git/modules` is always populated, so the superproject
  fetch used to fetch every submodule over the network *as well*.
  It now passes `--no-recurse-submodules` (PR #228). Submodules are
  the next step's job (`tools/fetch_submodules.py`).
- **The release freeze checklist gets a `GH_TOKEN`** (PR #229).
  `tools/read_hardware_evidence.py` shells out to `gh api`; without a
  token `gh` exits 4 ("gh auth login") and the `hardware` item fails
  with "could not list the hardware runs (auth or network)".

---

## 3. A one-shot health check

Run this on the runner before trusting a `hardware.yml` run:

```powershell
$hosts = "$env:SystemRoot\System32\drivers\etc\hosts"
"hosts github.com : " + ((Select-String -Path $hosts -Pattern '^\s*[0-9.]+.*\bgithub\.com' |
    ForEach-Object { $_.Line.Trim() }) -join '; ')
"github.com:443   : " + (Test-NetConnection github.com -Port 443 -InformationLevel Quiet)
"api.github.com:443: " + (Test-NetConnection api.github.com -Port 443 -InformationLevel Quiet)
"runner.gitconfig : " + (Test-Path 'C:\actions-runner\_work\runner.gitconfig')
"nvidia-smi       : " + (nvidia-smi --query-gpu=name,driver_version --format=csv,noheader)
```

A healthy machine prints no `hosts` pin, `True` for both connections,
`True` for the config file, and a GPU line.
