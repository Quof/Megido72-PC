"""Print identity of APK files: package, version, split name, signing certificate (subject + SHA-256).
usage: apkinfo.py <apk> [<apk> ...]"""
import hashlib, logging, sys
logging.disable(logging.CRITICAL)
from loguru import logger
logger.remove()
from androguard.core.apk import APK

for path in sys.argv[1:]:
    a = APK(path)
    man = a.get_android_manifest_xml()
    split = man.get("split") if man is not None else None
    certs = a.get_certificates()
    print(f"{path}")
    print(f"  package={a.get_package()} versionName={a.get_androidversion_name()} versionCode={a.get_androidversion_code()} split={split}")
    print(f"  signed v1={a.is_signed_v1()} v2={a.is_signed_v2()} v3={a.is_signed_v3()}")
    for c in certs:
        der = c.dump()
        print(f"  cert subject: {c.subject.human_friendly}")
        print(f"  cert sha256 : {hashlib.sha256(der).hexdigest()}")
