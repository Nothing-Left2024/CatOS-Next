import pycdlib, inspect
for name in ('new', 'add_file', 'add_directory', 'add_eltorito', 'eltorito_boot_catalog', 'get_file_from_iso', 'write', 'list_children', 'rm_file', 'open_file_from_iso', 'rm_directory'):
    try:
        print(name, inspect.signature(getattr(pycdlib.PyCdlib, name)))
    except Exception as e:
        print(name, 'ERR', e)
