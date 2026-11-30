"""Generate glibconfig.h from GLib's glibconfig.h.in for x86_64 Linux/glibc.

Stands in for meson's configure_file(); values match what meson computes
on this platform. Usage: gen_glibconfig.py <glibconfig.h.in> <glibconfig.h>
"""
import re
import sys

src, out = sys.argv[1], sys.argv[2]

values = {
    'g_af_inet': '2', 'g_af_inet6': '10', 'g_af_unix': '1',
    'g_msg_oob': '1', 'g_msg_peek': '2', 'g_msg_dontroute': '4',
    'g_bs_alien': 'BE', 'g_bs_native': 'LE', 'g_byte_order': 'G_LITTLE_ENDIAN',
    'g_dir_separator': '/', 'g_searchpath_separator': ':',
    'gint16': 'short', 'gint16_format': '"hi"', 'gint16_modifier': '"h"', 'guint16_format': '"hu"',
    'gint32': 'int', 'gint32_format': '"i"', 'gint32_modifier': '""', 'guint32_format': '"u"',
    'gint64': 'long', 'gint64_constant': '(val##L)', 'guint64_constant': '(val##UL)',
    'gint64_format': '"li"', 'gint64_modifier': '"l"', 'guint64_format': '"lu"', 'glib_extension': '',
    'gintbits': '32', 'glongbits': '64', 'gsizebits': '64',
    'gintptr_format': '"li"', 'gintptr_modifier': '"l"', 'guintptr_format': '"lu"',
    'glib_gpi_cast': '(glong)', 'glib_gpui_cast': '(gulong)', 'glib_intptr_type_define': 'long',
    'glib_long': '8', 'glib_void_p': '8', 'glib_size_t': '8', 'glib_ssize_t': '8',
    'GLIB_MAJOR_VERSION': '2', 'GLIB_MINOR_VERSION': '91', 'GLIB_MICRO_VERSION': '0',
    'glib_msize_type': 'LONG', 'glib_size_type_define': 'long',
    'gsize_format': '"lu"', 'gsize_modifier': '"l"', 'gssize_format': '"li"', 'gssize_modifier': '"l"',
    'glib_os': '#define G_OS_UNIX', 'glib_vacopy': '', 'g_module_suffix': '"so"',
    'g_pid_format': '"i"', 'g_pid_type': 'int', 'g_pollfd_format': '"%d"',
    'g_pollin': '1', 'g_pollpri': '2', 'g_pollout': '4', 'g_pollerr': '8',
    'g_pollhup': '16', 'g_pollnval': '32', 'g_threads_impl_def': 'POSIX',
}

# True -> "#define X", string -> "#define X <value>", missing -> "#undef"
defines = {
    'G_ATOMIC_LOCK_FREE': True, 'G_HAVE_GROWING_STACK': '0', 'GLIB_HAVE_ALLOCA_H': True,
    'GLIB_STATIC_COMPILATION': '1', 'GLIB_USING_SYSTEM_PRINTF': True,
}


def subst(match):
    key = match.group(1)
    if key not in values:
        sys.exit('gen_glibconfig.py: no value for @%s@' % key)
    return values[key]


def mesondefine(match):
    key = match.group(1)
    val = defines.get(key)
    if val is None:
        return '/* #undef %s */' % key
    return '#define %s' % key if val is True else '#define %s %s' % (key, val)


text = open(src, encoding='utf-8').read()
text = re.sub(r'@([A-Za-z0-9_]+)@', subst, text)
text = re.sub(r'#mesondefine ([A-Za-z0-9_]+)', mesondefine, text)
open(out, 'w', encoding='utf-8').write(text)
