#!/usr/bin/env python3
"""Upload firmware files to a fixed GitHub Release."""

import argparse
import json
import os
import pathlib
import urllib.error
import urllib.request


def request(method, url, token, data=None, headers=None):
    all_headers = {
        "Authorization": "Bearer " + token,
        "Accept": "application/vnd.github+json",
        "User-Agent": "caogen-supermini-ci",
    }
    all_headers.update(headers or {})
    req = urllib.request.Request(url, data=data, headers=all_headers, method=method)
    try:
        with urllib.request.urlopen(req) as response:
            return response.status, response.read()
    except urllib.error.HTTPError as error:
        return error.code, error.read()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--tag", required=True)
    parser.add_argument("--dir", required=True)
    args = parser.parse_args()

    token = os.environ.get("GH_TOKEN", "")
    repo = os.environ.get("GITHUB_REPOSITORY", "")
    if not token or not repo:
        raise SystemExit("GH_TOKEN and GITHUB_REPOSITORY are required")

    files = sorted(pathlib.Path(args.dir).glob("*.bin"))
    if not files:
        print("no firmware files, skip release")
        return

    api = "https://api.github.com"
    status, body = request("GET", f"{api}/repos/{repo}/releases/tags/{args.tag}", token)
    if status == 404:
        payload = json.dumps(
            {
                "tag_name": args.tag,
                "name": "Caogen SuperMini firmware",
                "body": "Auto build " + os.environ.get("GITHUB_SHA", ""),
                "prerelease": True,
            }
        ).encode()
        status, body = request(
            "POST",
            f"{api}/repos/{repo}/releases",
            token,
            data=payload,
            headers={"Content-Type": "application/json"},
        )
        print("create release:", status)
    if status not in (200, 201):
        raise SystemExit(f"release api {status}: {body.decode('utf-8', 'replace')[:400]}")

    release = json.loads(body)
    release_id = str(release["id"])
    status, assets_body = request(
        "GET", f"{api}/repos/{repo}/releases/{release_id}/assets", token
    )
    existing = {}
    if status == 200:
        for asset in json.loads(assets_body):
            existing[asset["name"]] = asset["id"]

    for file in files:
        if file.name in existing:
            request(
                "DELETE",
                f"{api}/repos/{repo}/releases/assets/{existing[file.name]}",
                token,
            )
            print("replace asset:", file.name)
        status, upload_body = request(
            "POST",
            f"https://uploads.github.com/repos/{repo}/releases/{release_id}/assets"
            f"?name={file.name}",
            token,
            data=file.read_bytes(),
            headers={"Content-Type": "application/octet-stream"},
        )
        print("upload:", file.name, status, file.stat().st_size)
        if status != 201:
            raise SystemExit(
                f"upload {file.name} failed {status}: "
                f"{upload_body.decode('utf-8', 'replace')[:400]}"
            )


if __name__ == "__main__":
    main()
