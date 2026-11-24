import pycdlib, inspect
print('version:', getattr(pycdlib, '__version__', '?'))
print('open sig:', inspect.signature(pycdlib.PyCdlib.open))
