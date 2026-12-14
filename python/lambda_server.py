"""lambda_batch_base の HTTP サーバ（Python / FastAPI）。C++ 版は cpp/main/lambda_server.cpp。

ローカル:  PORT=8000 python lambda_server.py     （http://127.0.0.1:8000/html/index.html）
Lambda  :  bootstrap が lambda-adapter と uvicorn を起動する（ポート 8080）。Mangum は使わない

静的ファイルは HTML_DIR（既定 html か ../html）。
"""
import os
import sys

from fastapi import FastAPI, Request
from fastapi.middleware.cors import CORSMiddleware
from fastapi.responses import PlainTextResponse, RedirectResponse
from fastapi.staticfiles import StaticFiles

from testsv_api_hello import router as hello_router
from testsv_api_user import router as user_router
from safieapi import router as auth_router
from testsv_api_object import router as object_router
from testsv_api_batch import router as batch_router


def html_dir() -> str:
    if os.environ.get("HTML_DIR"):
        return os.environ["HTML_DIR"]
    here = os.path.dirname(os.path.abspath(__file__))
    for c in ("html", os.path.join(here, "html"), os.path.join(here, "..", "html")):
        if os.path.isdir(c):
            return c
    return "html"


app = FastAPI()

app.add_middleware(
    CORSMiddleware,
    allow_origins=["*"],
    allow_credentials=False,
    allow_methods=["*"],
    allow_headers=["*"],
    expose_headers=["ETag"],
)

app.mount("/html", StaticFiles(directory=html_dir()), name="static")

for r in (hello_router, user_router, auth_router, object_router, batch_router):
    app.include_router(r, prefix="/api")


@app.get("/")
def root():
    return RedirectResponse(url="/html/index.html")


@app.get("/health")
def health():
    return PlainTextResponse("ok")


@app.post("/events")
async def events(request: Request):
    # Lambda の HTTP 以外のイベント（EventBridge など）は lambda-adapter がここへ POST してくる
    body = await request.body()
    print("event: %s" % body[:300].decode("utf-8", "replace"), file=sys.stderr)
    return {"status": "ignored"}


if __name__ == "__main__":
    import uvicorn
    port = int(os.environ.get("PORT") or os.environ.get("POST") or "8080")
    uvicorn.run(app, host="0.0.0.0", port=port, log_level="info")
