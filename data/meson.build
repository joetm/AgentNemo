icondir = join_paths('icons', 'hicolor', 'scalable', 'apps')
install_data(
  join_paths(icondir, 'agentnemo.svg'),
  install_dir: join_paths(datadir, icondir),
  rename: '@0@.svg'.format(application_id)
)

icondir = join_paths('icons', 'hicolor', 'symbolic', 'apps')

install_data(
  join_paths(icondir, 'agentnemo-symbolic.svg'),
  install_dir: join_paths(datadir, icondir),
  rename: '@0@-symbolic.svg'.format(application_id)
)

po_dir = join_paths(meson.project_source_root(), 'po')

desktop_conf = configuration_data()

desktop_conf.set('icon', application_id)
desktop_conf.set('name', application_name)
desktop_conf.set('exec', executable_name)

desktop = i18n.merge_file(
  input: configure_file(
    input: files('agentnemo.desktop.in.in'),
    output: 'agentnemo.desktop.in',
    configuration: desktop_conf
  ),
  output: '@0@.desktop'.format(application_id),
  install: true,
  install_dir: desktopdir,
  po_dir: po_dir,
  type: 'desktop'
)

desktop_autorun_software = i18n.merge_file(
  input: 'nautilus-autorun-software.desktop.in',
  output: 'nautilus-autorun-software.desktop',
  install: true,
  install_dir: desktopdir,
  po_dir: po_dir,
  type: 'desktop'
)

# get current date, used as build date for snapshots between releases
today = 'unknown'
date = find_program('date', required: false)
if date.found()
  r = run_command(date, '-I')
  if r.returncode() == 0
    today = r.stdout().strip()
  endif
endif

appdata_conf = configuration_data()

appdata_conf.set('appid', application_id)
appdata_conf.set('name', application_name)
appdata_conf.set('build-date', today)
appdata_conf.set('release-version', meson.project_version())

appdata = i18n.merge_file(
  input: configure_file(
    input: files('agentnemo.metainfo.xml.in.in'),
    output: 'agentnemo.metainfo.xml.in',
    configuration: appdata_conf
  ),
  output: '@0@.metainfo.xml'.format(application_id),
  install: true,
  install_dir: join_paths(datadir, 'metainfo'),
  po_dir: po_dir
)

service_conf = configuration_data()
service_conf.set('appid', application_id)
service_conf.set('bindir', join_paths(prefix, bindir))
service_conf.set('exec', executable_name)

configure_file(
  input: 'agentnemo.service.in',
  output: '@0@.service'.format(application_id),
  configuration: service_conf,
  install_dir: servicedir
)

configure_file(
  input: 'org.freedesktop.FileManager1.service.in',
  output: 'org.freedesktop.FileManager1.service',
  configuration: service_conf,
  install_dir: servicedir
)

search_provider_conf = configuration_data()

search_provider_conf.set('appid', application_id)
search_provider_conf.set('path', application_path)

configure_file(
  configuration: search_provider_conf,
  input: files('agentnemo.search-provider.ini.in'),
  install_dir: join_paths(datadir, 'gnome-shell', 'search-providers'),
  output: '@0@.search-provider.ini'.format(application_id)
)

# AppArmor profile granting the "userns" permission, so that the
# bubblewrap-sandboxed thumbnailers work on systems restricting
# unprivileged user namespaces (Ubuntu >= 23.10). Mirrors the profile
# Ubuntu ships for /usr/bin/nautilus.
apparmordir = get_option('apparmordir')
apparmor_opt = get_option('apparmor')
install_apparmor = apparmor_opt.enabled() or (apparmor_opt.auto() and fs.is_dir(apparmordir))

if install_apparmor
  # Attach to the configured install location as well as the two common
  # ones, so the profile keeps working if the app is installed elsewhere.
  apparmor_bindirs = []
  foreach d : [join_paths(prefix, bindir), '/usr/bin', '/usr/local/bin']
    stripped = d.strip('/')
    if stripped not in apparmor_bindirs
      apparmor_bindirs += stripped
    endif
  endforeach

  apparmor_conf = configuration_data()
  apparmor_conf.set('name', executable_name)
  apparmor_conf.set('attach',
    '/{@0@}/@1@'.format(','.join(apparmor_bindirs), executable_name))

  configure_file(
    input: 'agentnemo.apparmor.in',
    output: executable_name,
    configuration: apparmor_conf,
    install_dir: apparmordir
  )

  meson.add_install_script(
    meson.project_source_root() / 'build-aux' / 'meson' / 'reload-apparmor.sh',
    apparmordir / executable_name
  )
endif

gnome.compile_schemas(
  build_by_default: true,
  depend_files: 'org.example.agentnemo.gschema.xml'
)

install_data(
  'org.example.agentnemo.gschema.xml',
  install_dir: join_paths(datadir, 'glib-2.0', 'schemas')
)

desktop_file_validate = find_program('desktop-file-validate', required: false)
if desktop_file_validate.found()
  test(
    'validate-desktop',
    desktop_file_validate,
    args: [
      desktop.full_path()
    ],
    depends: [
      desktop,
    ]
  )
  test(
    'validate-desktop-autorun-software',
    desktop_file_validate,
    args: [
      desktop_autorun_software.full_path()
    ],
    depends: [
      desktop_autorun_software,
    ]
  )
endif

appstreamcli = find_program('appstreamcli', required: false)
if appstreamcli.found()
  test(
    'validate-appdata', appstreamcli,
    args: [
      'validate', '--no-net', appdata.full_path()
    ],
    depends: [
      appdata,
    ]
  )
endif

subdir('ontology')
subdir('tracker')
