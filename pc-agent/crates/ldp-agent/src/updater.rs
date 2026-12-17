//! Self update: GitHub release metadata -> download -> **minisign (ed25519)
//! signature verification** -> replace the running executable.
//!
//! Nothing is written over the current executable unless the signature of the
//! downloaded bytes verifies against the embedded public key.
//!
//! Release convention (see README): tag `pc-agent-vX.Y.Z`, assets
//! `ldp-agent-<os>-<arch>[.exe]` and `ldp-agent-<os>-<arch>[.exe].minisig`.

use anyhow::{anyhow, bail, Context, Result};
use minisign_verify::{PublicKey, Signature};
use serde::Deserialize;

/// Base64 minisign public key (the second line of a `minisign.pub` file).
///
/// PLACEHOLDER: replace with the real release key before publishing the first
/// signed release. While the placeholder is in place every update is refused.
pub const PUBLIC_KEY: &str = "RWQ_PLACEHOLDER_REPLACE_WITH_RELEASE_PUBLIC_KEY";
pub const TAG_PREFIX: &str = "pc-agent-v";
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
                binary_url: b.browser_download_url.clone(),
                sig_url: s.browser_download_url.clone(),
            })
        })
        .max_by_key(|c| c.version)
}

/// Verify `data` against a minisign signature file text.
pub fn verify_signature(public_key_b64: &str, data: &[u8], signature_text: &str) -> Result<()> {
    if public_key_b64.contains("PLACEHOLDER") {
        bail!("no release public key is embedded in this build; refusing to update");
    }
    let pk = PublicKey::from_base64(public_key_b64).map_err(|e| anyhow!("bad public key: {e}"))?;
    let sig = Signature::decode(signature_text).map_err(|e| anyhow!("bad signature file: {e}"))?;
    pk.verify(data, &sig, false)
        .map_err(|e| anyhow!("signature verification failed: {e}"))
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
        let tmp = std::env::temp_dir().join(format!("ldp-agent-update-{}", std::process::id()));
        let mut opts = std::fs::OpenOptions::new();
        opts.write(true).create_new(true);
        #[cfg(unix)]
        {
            use std::os::unix::fs::OpenOptionsExt;
            opts.mode(0o700);
        }
        let mut f = opts.open(&tmp).context("create temp file")?;
        f.write_all(bytes)?;
        f.sync_all()?;
        drop(f);
        let r = self_replace::self_replace(&tmp);
        let _ = std::fs::remove_file(&tmp);
        r.context("replace executable")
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
    let bin = http.get_bytes(&c.binary_url, MAX_BINARY_BYTES)?;
    let sig = http.get_bytes(&c.sig_url, 16 * 1024)?;
    let sig = String::from_utf8(sig).context("signature is not UTF-8")?;
    verify_signature(public_key, &bin, &sig)?;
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

    fn sign(k: &Keys, data: &[u8]) -> String {
        minisign::sign(
            Some(&k.pk_obj),
            &k.sk,
            data,
            Some("trusted"),
            Some("untrusted"),
        )
        .unwrap()
        .into_string()
    }

    #[test]
    fn accepts_valid_signature() {
        let k = keys();
        let data = b"new binary";
        verify_signature(&k.pk, data, &sign(&k, data)).unwrap();
    }

    #[test]
    fn rejects_tampered_data_wrong_key_garbage_and_placeholder() {
        let k = keys();
        let data = b"new binary";
        let sig = sign(&k, data);
        assert!(verify_signature(&k.pk, b"new binarY", &sig).is_err());
        let other = keys();
        assert!(verify_signature(&other.pk, data, &sig).is_err());
        assert!(verify_signature(&k.pk, data, "garbage").is_err());
        assert!(verify_signature(&k.pk, data, "").is_err());
        assert!(verify_signature("not base64!", data, &sig).is_err());
        assert!(verify_signature(PUBLIC_KEY, data, &sig).is_err());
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

    struct FakeHttp(HashMap<String, Vec<u8>>);
    impl Http for FakeHttp {
        fn get_text(&self, url: &str) -> Result<String> {
            Ok(String::from_utf8(self.0[url].clone())?)
        }
        fn get_bytes(&self, url: &str, _max: u64) -> Result<Vec<u8>> {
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
        FakeHttp(m)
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
