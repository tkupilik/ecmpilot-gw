"""ctypes adapter for caller-owned HA serializer buffers."""
import ctypes as c


class HaJson:
    def __init__(self, lib):
        self.lib = lib
        for name in ('state', 'diagnostics', 'unavailable'):
            function = getattr(lib, 'gw_ha_' + name + '_json')
            function.argtypes = [c.c_void_p, c.c_size_t]
            function.restype = c.c_size_t
        lib.gw_ha_discovery_json.argtypes = [c.c_void_p, c.c_size_t, c.c_size_t] + [c.c_char_p]*5 + [c.c_uint]
        lib.gw_ha_discovery_json.restype = c.c_size_t

    def _call(self, name, *args, capacity=3072):
        buffer = c.create_string_buffer(capacity)
        length = getattr(self.lib, 'gw_ha_' + name + '_json')(buffer, capacity, *args)
        if not length:
            assert buffer.value == b''
            return None
        assert length == len(buffer.value)
        return buffer.value

    def state(self, **kwargs): return self._call('state', **kwargs)
    def diagnostics(self, **kwargs): return self._call('diagnostics', **kwargs)
    def unavailable(self, **kwargs): return self._call('unavailable', **kwargs)
    def discovery(self, *args, **kwargs): return self._call('discovery', *args, **kwargs)
