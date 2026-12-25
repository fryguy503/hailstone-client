#!/usr/bin/env python3
"""web/serve.py with folders of this computer in GitHub's place, for drive.mjs --github (docs/web.md "Checking it").

github.com/OWNER/REPO's newest release is FOLDER/OWNER/REPO/. Every other address answers 404: nothing goes out.
"""
import email.message
import pathlib
import re
import sys
import urllib.error

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent.parent))
import serve  # noqa: E402


class LocalGitHub(serve.Upstream):
    def __init__(self, folder):
        super().__init__()
        self.folder = folder

    def open(self, url):
        if not self.allows(url):
            raise serve.Refused('it fetches from GitHub alone')
        match = re.fullmatch(r'https://github\.com/([\w-]+)/([\w-]+)/releases/latest/download/([\w-][\w.-]*)', url)
        path = pathlib.Path(self.folder, *match.groups()) if match else None
        found = path is not None and path.is_file()
        print('GET', url, 200 if found else 404, flush=True)
        if not found:
            raise urllib.error.HTTPError(url, 404, 'Not Found', email.message.Message(), None)
        file = path.open('rb')
        return Answer(file, url, path.stat().st_size)


class Answer:
    status = 200

    def __init__(self, file, url, size):
        self.file, self.url, self.headers = file, url, {'Content-Length': str(size)}
        self.read1 = file.read

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.file.close()


if __name__ == '__main__':
    folder = sys.argv.pop(1)
    serve.Upstream = lambda: LocalGitHub(folder)
    serve.main()
