import pycdlib
methods = [m for m in dir(pycdlib.PyCdlib) if not m.startswith('_')]
print('\n'.join(methods))
