"""aws_sigv4.py を botocore の署名と突き合わせる（開発用。botocore が要る）"""
import datetime, sys, os
sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "python"))
from unittest import mock
import aws_sigv4 as sv
from botocore.auth import SigV4Auth, S3SigV4Auth, S3SigV4QueryAuth
from botocore.awsrequest import AWSRequest
from botocore.credentials import Credentials

AK, SK, TK = "AKIDEXAMPLE", "wJalrXUtnFEMI/K7MDENG+bPxRfiCYEXAMPLEKEY", "TOKEN/with+chars=="
c = sv.Credentials(AK, SK, TK)
bc = Credentials(AK, SK, TK)
fixed = datetime.datetime(2026, 12, 14, 1, 2, 3)
amz = "20261214T010203Z"
ok = True

def check(name, a, b):
    global ok
    r = a == b
    ok &= r
    print(("PASS " if r else "FAIL ") + name)
    if not r:
        print("  mine:", a); print("  boto:", b)

with mock.patch("botocore.auth.get_current_datetime", return_value=fixed):
    # Batch SubmitJob（JSON POST）
    body = b'{"jobName":"j1","jobQueue":"q","jobDefinition":"d"}'
    r = AWSRequest("POST", "https://batch.ap-northeast-1.amazonaws.com/v1/submitjob", data=body,
                   headers={"Content-Type": "application/json"})
    SigV4Auth(bc, "batch", "ap-northeast-1").add_auth(r)
    mine = sv.sign_headers("POST", "batch.ap-northeast-1.amazonaws.com", "/v1/submitjob", [],
                           {"Content-Type": "application/json"}, body, "ap-northeast-1", "batch", c, amz)
    check("batch submitjob header", mine["Authorization"], r.headers["Authorization"])
    # S3 CreateMultipartUpload（POST ?uploads）キーに日本語と空白
    key = "/uploads/u1/%s" % sv.uri_encode("動画 1.mp4", False)
    host = "bkt.s3.ap-northeast-1.amazonaws.com"
    r = AWSRequest("POST", "https://%s%s?uploads" % (host, key), data=b"")
    S3SigV4Auth(bc, "s3", "ap-northeast-1").add_auth(r)
    mine = sv.sign_headers("POST", host, key, [("uploads", "")], {}, b"", "ap-northeast-1", "s3", c, amz)
    check("s3 create multipart header", mine["Authorization"], r.headers["Authorization"])
    # presigned PUT（partNumber, uploadId）
    r = AWSRequest("PUT", "https://%s%s?partNumber=3&uploadId=abc.DEF-1~_" % (host, key))
    S3SigV4QueryAuth(bc, "s3", "ap-northeast-1", expires=3600).add_auth(r)
    mine = sv.presign_url("PUT", host, key, [("partNumber", "3"), ("uploadId", "abc.DEF-1~_")],
                          "ap-northeast-1", "s3", c, 3600, amz)
    import urllib.parse as up
    a = dict(up.parse_qsl(up.urlsplit(mine).query)); b = dict(up.parse_qsl(up.urlsplit(r.url).query))
    check("s3 presign signature", a.get("X-Amz-Signature"), b.get("X-Amz-Signature"))
sys.exit(0 if ok else 1)
