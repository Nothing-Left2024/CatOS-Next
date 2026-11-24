import pathlib
h = pathlib.Path(r"build\demo_ce3.ce").read_bytes()
print("host demo_ce3.ce:", len(h))
print(h.hex())
