from fastapi import FastAPI, APIRouter,Body, Request, Header, Depends

import json


router = APIRouter()


def init_hello():
	print("init_hello()")

init_hello()

def extract_bearer_token(auth_header):
    if not auth_header:
        return ""
    auth_header = auth_header.strip()
    if auth_header.lower().startswith("bearer"):
        rest = auth_header[6:]
        parts = rest.lstrip().split(None, 1)
        if parts:
            return parts[0].strip()
    return ""


@router.get("/hello/v0/hello")
async def api_hello_hello(request: Request,
    authorization: str = Header(None)):
    try:
        body = await request.json()
    except:
        pass
    res={}
    res["status"] = "success"
    res["hello"] = "hello from python"
    return res

@router.post("/hello/v0/hello")
async def api_hello_hello(request: Request,
    authorization: str = Header(None)):

    try:
        body = await request.json()
    except:
        pass
    res={}
    res["status"] = "success"
    res["hello"] = "hello from python"
    return res

@router.post("/hello/v0/hello2")
async def api_hello_hello2(request: Request,
    authorization: str = Header(None)):
    try:
        body = await request.json()
    except:
        pass
    res={}
    res["status"] = "success"
    res["bear"] = extract_bearer_token(authorization)
    try:
        hoge=body["hoge"]
        res["hoge"] = hoge
    except:
        pass
    return res

