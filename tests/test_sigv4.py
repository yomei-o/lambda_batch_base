"""C++ の aws_sigv4.h と Python の aws_sigv4.py が同じ署名を出すか

    python tests/test_sigv4.py <sigv4_cli の exe>
"""
import os, subprocess, sys
sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "python"))
import aws_sigv4 as sv

c = sv.Credentials("AKIDEXAMPLE", "wJalrXUtnFEMI/K7MDENG+bPxRfiCYEXAMPLEKEY", "TOKEN/with+chars==")
amz = "20261214T010203Z"
body = b'{"jobName":"j1","jobQueue":"q","jobDefinition":"d"}'
host = "bkt.s3.ap-northeast-1.amazonaws.com"
key = "/uploads/u1/" + sv.uri_encode("動画 1.mp4", False)
py = [
    sv.sign_headers("POST", "batch.ap-northeast-1.amazonaws.com", "/v1/submitjob", [],
                    {"Content-Type": "application/json"}, body, "ap-northeast-1", "batch", c, amz)["Authorization"],
    sv.sign_headers("POST", host, key, [("uploads", "")], {}, b"", "ap-northeast-1", "s3", c, amz)["Authorization"],
    sv.presign_url("PUT", host, key, [("partNumber", "3"), ("uploadId", "abc.DEF-1~_")],
                   "ap-northeast-1", "s3", c, 3600, amz),
]
cpp = subprocess.run([os.path.abspath(sys.argv[1])], capture_output=True, text=True, check=True).stdout.splitlines()
ok = True
for name, a, b in zip(["batch header", "s3 header", "s3 presign"], py, cpp):
    r = a == b
    ok &= r
    print(("PASS " if r else "FAIL ") + name)
    if not r:
        print("  py :", a); print("  cpp:", b)
sys.exit(0 if ok and len(cpp) == 3 else 1)
