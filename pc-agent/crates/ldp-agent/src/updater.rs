//! Self update: GitHub release metadata -> download -> **minisign (ed25519)
//! signature verification** -> replace the running executable.
//!
//! Nothing is written over the current executable unless the signature of the
//! downloaded bytes verifies against the embedded public key.
//!
//! Release convention (see README): tag `pc-agent-vX.Y.Z`, assets
//! `ldp-agent-<os>-<arch>[.exe]` and `ldp-agent-<os>-<arch>[.exe].minisig`.
//!
//! The signature is bound to the artifact: the signed *trusted comment* must
//! be exactly `file:<asset> version:<x.y.z>` ([`trusted_comment`]), and it is
//! compared with the asset and version the update was selected for. A
//! genuinely signed old (or other-platform) binary attached to a new tag is
//! therefore refused.

use anyhow::{anyhow, bail, Context, Result};
use minisign_verify::{PublicKey, Signature};
use serde::Deserialize;

/// Base64 minisign public key (the second line of a `minisign.pub` file).
///
/// PLACEHOLDER: replace with the real release key before publishing the first
/// signed release. While the placeholder is in place every update is refused.
pub const PUBLIC_KEY: &str = "RWQ_PLACEHOLDER_REPLACE_WITH_RELEASE_PUBLIC_KEY";
pub const TAG_PREFIX: &str = "pc-agent-v";
/// GitHub repository the updater reads releases from (fixed on purpose: the
/// embedded public key pins the publisher, and a config file cannot redirect it).
pub const UPDATE_REPO: &str = "windschord/loupedeck-standalone";
const MAX_BINARY_BYTES: u64 = 64 * 1024 * 1024;

#[derive(Debug, Deserialize)]
pub struct Release {
    pub tag_name: String,
    #[serde(default)]
    pub draft: bool,
    #[serde(default)]
    pub prerelease: bool,
    #[serde(default)]
    pub assets: Vec<Asset>,
}

#[derive(Debug, Deserialize)]
pub struct Asset {
    pub name: String,
    pub browser_download_url: String,
}

/// Parsed `major.minor.patch`.
pub fn parse_version(s: &str) -> Option<(u64, u64, u64)> {
    let s = s
        .strip_prefix(TAG_PREFIX)
        .or_else(|| s.strip_prefix('v'))
        .unwrap_or(s);
    let mut it = s.split('.');
    let v = (
        it.next()?.parse().ok()?,
        it.next()?.parse().ok()?,
        it.next()?.parse().ok()?,
    );
    it.next().is_none().then_some(v)
}

/// Asset name for this platform.
pub fn asset_name(os: &str, arch: &str) -> String {
    let ext = if os == "windows" { ".exe" } else { "" };
    format!("ldp-agent-{os}-{arch}{ext}")
}

pub struct Candidate {
    pub version: (u64, u64, u64),
    pub tag: String,
    /// Name of the binary asset (what the signature must name).
    pub asset: String,
    pub binary_url: String,
    pub sig_url: String,
}

/// Pick the newest non-draft, non-prerelease agent release that is newer than
/// `current` and has both the binary and its signature for this platform.
pub fn select(releases: &[Release], current: &str, os: &str, arch: &str) -> Option<Candidate> {
    let cur = parse_version(current)?;
    let bin = asset_name(os, arch);
    let sig = format!("{bin}.minisig");
    releases
        .iter()
        .filter(|r| !r.draft && !r.prerelease && r.tag_name.starts_with(TAG_PREFIX))
        .filter_map(|r| {
            let v = parse_version(&r.tag_name)?;
            let b = r.assets.iter().find(|a| a.name == bin)?;
            let s = r.assets.iter().find(|a| a.name == sig)?;
            (v > cur).then(|| Candidate {
                version: v,
                tag: r.tag_name.clone(),
                asset: bin.clone(),
                binary_url: b.browser_download_url.clone(),
                sig_url: s.browser_download_url.clone(),
            })
        })
        .max_by_key(|c| c.version)
}

/// The trusted comment a release signature must carry.
pub fn trusted_comment(asset: &str, version: (u64, u64, u64)) -> String {
    format!(
        "file:{asset} version:{}.{}.{}",
        version.0, version.1, version.2
    )
}

/// Refuse to continue while the build still embeds the placeholder key.
pub fn check_public_key(public_key_b64: &str) -> Result<()> {
    if public_key_b64.contains("PLACEHOLDER") {
        bail!("no release public key is embedded in this build; refusing to update");
    }
    Ok(())
}

/// Verify `data` against a minisign signature file text, and that the signed
/// trusted comment names exactly this `asset` and `version`.
pub fn verify_signature(
    public_key_b64: &str,
    data: &[u8],
    signature_text: &str,
    asset: &str,
    version: (u64, u64, u64),
) -> Result<()> {
    check_public_key(public_key_b64)?;
    let pk = PublicKey::from_base64(public_key_b64).map_err(|e| anyhow!("bad public key: {e}"))?;
    let sig = Signature::decode(signature_text).map_err(|e| anyhow!("bad signature file: {e}"))?;
    // verifies the global signature over the trusted comment as well
    pk.verify(data, &sig, false)
        .map_err(|e| anyhow!("signature verification failed: {e}"))?;
    let want = trusted_comment(asset, version);
    if sig.trusted_comment() != want {
        bail!(
            "signature is for a different artifact (signed: {:?}, expected: {want:?})",
            sig.trusted_comment()
        );
    }
    Ok(())
}

/// Network access, abstracted for tests.
pub trait Http {
    fn get_text(&self, url: &str) -> Result<String>;
    fn get_bytes(&self, url: &str, max: u64) -> Result<Vec<u8>>;
}

/// Installs a verified binary (replaces the running executable).
pub trait Installer {
    fn install(&self, bytes: &[u8]) -> Result<()>;
}

pub struct UreqHttp;

impl UreqHttp {
    fn check(url: &str) -> Result<()> {
        if !url.starts_with("https://") {
            bail!("refusing non-HTTPS URL: {url}");
        }
        Ok(())
    }
}

impl Http for UreqHttp {
    fn get_text(&self, url: &str) -> Result<String> {
        Self::check(url)?;
        let mut r = ureq::get(url)
            .header("Accept", "application/vnd.github+json")
            .header(
                "User-Agent",
                concat!("ldp-agent/", env!("CARGO_PKG_VERSION")),
            )
            .call()?;
        Ok(r.body_mut()
            .with_config()
            .limit(4 * 1024 * 1024)
            .read_to_string()?)
    }
    fn get_bytes(&self, url: &str, max: u64) -> Result<Vec<u8>> {
        Self::check(url)?;
        let mut r = ureq::get(url)
            .header(
                "User-Agent",
                concat!("ldp-agent/", env!("CARGO_PKG_VERSION")),
            )
            .call()?;
        Ok(r.body_mut().with_config().limit(max).read_to_vec()?)
    }
}

pub struct SelfReplaceInstaller;

impl Installer for SelfReplaceInstaller {
    fn install(&self, bytes: &[u8]) -> Result<()> {
        use std::io::Write;
        // Next to the running executable (same file system, directory that
        // only the owner of the installation can write), exclusive random name.
        let exe = std::env::current_exe().context("locate the running executable")?;
        let dir = exe.parent().context("executable has no parent directory")?;
        let mut f = tempfile::NamedTempFile::new_in(dir)
            .with_context(|| format!("create a temporary file in {}", dir.display()))?;
        f.write_all(bytes)?;
        f.as_file().sync_all()?;
        // the temporary file is removed when `f` is dropped
        self_replace::self_replace(f.path()).context("replace executable")
    }
}

#[derive(Debug, PartialEq, Eq)]
pub enum UpdateOutcome {
    UpToDate,
    Available(String),
    Installed(String),
}

/// Check for (and optionally install) an update.
///
/// On any verification failure this returns `Err` and `installer` is never called.
pub struct UpdateParams<'a> {
    pub repo: &'a str,
    pub current: &'a str,
    pub public_key: &'a str,
    pub os: &'a str,
    pub arch: &'a str,
    pub apply: bool,
}

pub fn run_update(
    http: &dyn Http,
    installer: &dyn Installer,
    p: &UpdateParams,
) -> Result<UpdateOutcome> {
    let UpdateParams {
        repo,
        current,
        public_key,
        os,
        arch,
        apply,
    } = *p;
    let url = format!("https://api.github.com/repos/{repo}/releases?per_page=30");
    let releases: Vec<Release> =
        serde_json::from_str(&http.get_text(&url)?).context("parse release metadata")?;
    let Some(c) = select(&releases, current, os, arch) else {
        return Ok(UpdateOutcome::UpToDate);
    };
    if !apply {
        return Ok(UpdateOutcome::Available(c.tag));
    }
    // before downloading up to 64 MiB that could never be verified
    check_public_key(public_key)?;
    let bin = http.get_bytes(&c.binary_url, MAX_BINARY_BYTES)?;
    let sig = http.get_bytes(&c.sig_url, 16 * 1024)?;
    let sig = String::from_utf8(sig).context("signature is not UTF-8")?;
    verify_signature(public_key, &bin, &sig, &c.asset, c.version)?;
    installer.install(&bin)?;
    Ok(UpdateOutcome::Installed(c.tag))
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::cell::RefCell;
    use std::collections::HashMap;

    struct Keys {
        pk: String,
        sk: minisign::SecretKey,
        pk_obj: minisign::PublicKey,
    }

    fn keys() -> Keys {
        let kp = minisign::KeyPair::generate_unencrypted_keypair(minisign::KeyAlgorithm::Ed25519)
            .unwrap();
        Keys {
            pk: kp.pk.to_base64(),
            pk_obj: kp.pk,
            sk: kp.sk,
        }
    }

    const ASSET: &str = "ldp-agent-linux-x86_64";
    const V2: (u64, u64, u64) = (0, 2, 0);

    /// Sign with an arbitrary trusted comment.
    fn sign_with(k: &Keys, data: &[u8], comment: &str) -> String {
        minisign::sign(
            Some(&k.pk_obj),
            &k.sk,
            data,
            Some(comment),
            Some("untrusted"),
        )
        .unwrap()
        .into_string()
    }

    /// Sign the way the release process does (`minisign -S -t ...`).
    fn sign(k: &Keys, data: &[u8]) -> String {
        sign_with(k, data, &trusted_comment(ASSET, V2))
    }

    fn verify(k: &Keys, data: &[u8], sig: &str) -> Result<()> {
        verify_signature(&k.pk, data, sig, ASSET, V2)
    }

    #[test]
    fn accepts_valid_signature() {
        let k = keys();
        let data = b"new binary";
        verify(&k, data, &sign(&k, data)).unwrap();
        assert_eq!(
            trusted_comment("ldp-agent-windows-x86_64.exe", (1, 20, 3)),
            "file:ldp-agent-windows-x86_64.exe version:1.20.3"
        );
    }

    #[test]
    fn signature_is_bound_to_asset_and_version() {
        let k = keys();
        let data = b"binary";
        // properly signed, but for an older version (rollback attempt)
        let old = sign_with(&k, data, &trusted_comment(ASSET, (0, 1, 0)));
        assert!(verify(&k, data, &old).is_err());
        let err = verify(&k, data, &old).unwrap_err().to_string();
        assert!(err.contains("different artifact"), "{err}");
        // properly signed, but for another platform
        let other = sign_with(&k, data, &trusted_comment("ldp-agent-linux-aarch64", V2));
        assert!(verify(&k, data, &other).is_err());
        let win = sign_with(
            &k,
            data,
            &trusted_comment("ldp-agent-windows-x86_64.exe", V2),
        );
        assert!(verify(&k, data, &win).is_err());
        // no / generic / near-miss trusted comments
        for c in [
            "",
            "trusted",
            "file:ldp-agent-linux-x86_64",
            "version:0.2.0",
            "file:ldp-agent-linux-x86_64 version:0.2.0 ",
            "file:ldp-agent-linux-x86_64  version:0.2.0",
            "file:ldp-agent-linux-x86_64 version:0.2.00",
            "file:ldp-agent-linux-x86_64 version:v0.2.0",
        ] {
            assert!(verify(&k, data, &sign_with(&k, data, c)).is_err(), "{c:?}");
        }
        // the trusted comment cannot be edited without breaking the signature
        let good = sign(&k, data);
        let forged = good.replace(
            "file:ldp-agent-linux-x86_64 version:0.2.0",
            "file:ldp-agent-linux-x86_64 version:0.9.0",
        );
        assert_ne!(good, forged);
        assert!(verify_signature(&k.pk, data, &forged, ASSET, (0, 9, 0)).is_err());
    }

    #[test]
    fn rejects_tampered_data_wrong_key_garbage_and_placeholder() {
        let k = keys();
        let data = b"new binary";
        let sig = sign(&k, data);
        assert!(verify(&k, b"new binarY", &sig).is_err());
        let other = keys();
        assert!(verify(&other, data, &sig).is_err());
        assert!(verify(&k, data, "garbage").is_err());
        assert!(verify(&k, data, "").is_err());
        assert!(verify_signature("not base64!", data, &sig, ASSET, V2).is_err());
        assert!(verify_signature(PUBLIC_KEY, data, &sig, ASSET, V2).is_err());
    }

    #[test]
    fn embedded_key_is_still_placeholder_or_valid() {
        // Guards against shipping a malformed key: either the explicit
        // placeholder or a parsable key.
        assert!(PUBLIC_KEY.contains("PLACEHOLDER") || PublicKey::from_base64(PUBLIC_KEY).is_ok());
    }

    #[test]
    fn version_parsing() {
        assert_eq!(parse_version("pc-agent-v1.2.3"), Some((1, 2, 3)));
        assert_eq!(parse_version("v0.1.0"), Some((0, 1, 0)));
        assert_eq!(parse_version("0.1.0"), Some((0, 1, 0)));
        assert_eq!(parse_version("1.2"), None);
        assert_eq!(parse_version("1.2.3.4"), None);
        assert_eq!(parse_version("fw-v1.2.3"), None);
        assert!(parse_version("0.10.0") > parse_version("0.9.9"));
    }

    fn rel(tag: &str, with_sig: bool, pre: bool) -> String {
        let b = asset_name("linux", "x86_64");
        let mut assets = vec![format!(
            r#"{{"name":"{b}","browser_download_url":"https://example.invalid/{tag}/{b}"}}"#
        )];
        if with_sig {
            assets.push(format!(
                r#"{{"name":"{b}.minisig","browser_download_url":"https://example.invalid/{tag}/{b}.minisig"}}"#
            ));
        }
        format!(
            r#"{{"tag_name":"{tag}","draft":false,"prerelease":{pre},"assets":[{}]}}"#,
            assets.join(",")
        )
    }

    fn metadata(rels: &[String]) -> String {
        format!("[{}]", rels.join(","))
    }

    #[test]
    fn selection_rules() {
        let rels: Vec<Release> = serde_json::from_str(&metadata(&[
            rel("fw-v9.0.0", true, false),
            rel("pc-agent-v0.2.0", true, false),
            rel("pc-agent-v0.3.0", false, false), // no signature asset
            rel("pc-agent-v0.4.0", true, true),   // prerelease
            rel("pc-agent-v0.1.0", true, false),
        ]))
        .unwrap();
        let c = select(&rels, "0.1.0", "linux", "x86_64").unwrap();
        assert_eq!(c.tag, "pc-agent-v0.2.0");
        assert!(select(&rels, "0.2.0", "linux", "x86_64").is_none());
        assert!(select(&rels, "0.1.0", "windows", "x86_64").is_none());
    }

    struct FakeHttp(HashMap<String, Vec<u8>>, RefCell<usize>);
    impl Http for FakeHttp {
        fn get_text(&self, url: &str) -> Result<String> {
            Ok(String::from_utf8(self.0[url].clone())?)
        }
        fn get_bytes(&self, url: &str, _max: u64) -> Result<Vec<u8>> {
            *self.1.borrow_mut() += 1;
            self.0.get(url).cloned().ok_or_else(|| anyhow!("404"))
        }
    }

    #[derive(Default)]
    struct FakeInstaller(RefCell<Vec<Vec<u8>>>);
    impl Installer for FakeInstaller {
        fn install(&self, bytes: &[u8]) -> Result<()> {
            self.0.borrow_mut().push(bytes.to_vec());
            Ok(())
        }
    }

    fn world(bin: &[u8], sig: &str) -> FakeHttp {
        let b = asset_name("linux", "x86_64");
        let mut m = HashMap::new();
        m.insert(
            "https://api.github.com/repos/o/r/releases?per_page=30".to_string(),
            metadata(&[rel("pc-agent-v0.2.0", true, false)]).into_bytes(),
        );
        m.insert(
            format!("https://example.invalid/pc-agent-v0.2.0/{b}"),
            bin.to_vec(),
        );
        m.insert(
            format!("https://example.invalid/pc-agent-v0.2.0/{b}.minisig"),
            sig.as_bytes().to_vec(),
        );
        FakeHttp(m, RefCell::new(0))
    }

    fn params<'a>(current: &'a str, key: &'a str, apply: bool) -> UpdateParams<'a> {
        UpdateParams {
            repo: "o/r",
            current,
            public_key: key,
            os: "linux",
            arch: "x86_64",
            apply,
        }
    }

    fn go(h: &FakeHttp, i: &FakeInstaller, key: &str, apply: bool) -> Result<UpdateOutcome> {
        run_update(h, i, &params("0.1.0", key, apply))
    }

    #[test]
    fn installs_only_after_valid_signature() {
        let k = keys();
        let bin = b"\x7fELF new";
        let h = world(bin, &sign(&k, bin));
        let i = FakeInstaller::default();
        assert_eq!(
            go(&h, &i, &k.pk, false).unwrap(),
            UpdateOutcome::Available("pc-agent-v0.2.0".into())
        );
        assert!(i.0.borrow().is_empty());
        assert_eq!(
            go(&h, &i, &k.pk, true).unwrap(),
            UpdateOutcome::Installed("pc-agent-v0.2.0".into())
        );
        assert_eq!(i.0.borrow().as_slice(), [bin.to_vec()]);
    }

    #[test]
    fn refuses_update_on_bad_signature() {
        let k = keys();
        let bin = b"\x7fELF new";
        // signature for different content (tampered download)
        let h = world(bin, &sign(&k, b"something else"));
        let i = FakeInstaller::default();
        assert!(go(&h, &i, &k.pk, true).is_err());
        assert!(i.0.borrow().is_empty(), "installer must not run");
        // signed by an attacker key
        let evil = keys();
        let h = world(bin, &sign(&evil, bin));
        assert!(go(&h, &i, &k.pk, true).is_err());
        // placeholder key refuses even a "valid" signature
        let h = world(bin, &sign(&k, bin));
        assert!(go(&h, &i, PUBLIC_KEY, true).is_err());
        assert!(i.0.borrow().is_empty());
    }

    #[test]
    fn placeholder_key_is_refused_before_downloading() {
        let k = keys();
        let h = world(b"bin", &sign(&k, b"bin"));
        let i = FakeInstaller::default();
        assert!(go(&h, &i, PUBLIC_KEY, true).is_err());
        assert_eq!(*h.1.borrow(), 0, "nothing may be downloaded");
        // a real key downloads binary and signature
        go(&h, &i, &k.pk, true).unwrap();
        assert_eq!(*h.1.borrow(), 2);
    }

    #[test]
    fn old_signed_binary_under_new_tag_is_refused() {
        let k = keys();
        let old = b"\x7fELF vulnerable 0.1.0";
        // the attacker publishes tag 0.2.0 with the genuinely signed 0.1.0 artifacts
        let h = world(old, &sign_with(&k, old, &trusted_comment(ASSET, (0, 1, 0))));
        let i = FakeInstaller::default();
        let e = go(&h, &i, &k.pk, true).unwrap_err().to_string();
        assert!(e.contains("different artifact"), "{e}");
        assert!(i.0.borrow().is_empty(), "installer must not run");
        // ... or with the signed binary of another architecture
        let h = world(
            old,
            &sign_with(&k, old, &trusted_comment("ldp-agent-linux-aarch64", V2)),
        );
        assert!(go(&h, &i, &k.pk, true).is_err());
        assert!(i.0.borrow().is_empty());
    }

    #[test]
    fn up_to_date() {
        let k = keys();
        let h = world(b"x", &sign(&k, b"x"));
        let i = FakeInstaller::default();
        let r = run_update(&h, &i, &params("0.2.0", &k.pk, true)).unwrap();
        assert_eq!(r, UpdateOutcome::UpToDate);
    }

    #[test]
    fn ureq_refuses_http() {
        assert!(UreqHttp.get_text("http://example.com/").is_err());
        assert!(UreqHttp.get_bytes("http://example.com/", 10).is_err());
    }
}
