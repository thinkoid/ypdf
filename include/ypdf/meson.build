vparts = meson.project_version().split('.')
vconf = configuration_data()
vconf.set('YPDF_VERSION_MAJOR', vparts[0])
vconf.set('YPDF_VERSION_MINOR', vparts.length() > 1 ? vparts[1] : '0')
vconf.set('YPDF_VERSION_PATCH', vparts.length() > 2 ? vparts[2] : '0')
vconf.set('YPDF_VERSION_STRING', meson.project_version())

configure_file(
    input : 'version.hh.in',
    output : 'version.hh',
    configuration : vconf,
    install : not meson.is_subproject(),
    install_dir : get_option('includedir') / 'ypdf')
