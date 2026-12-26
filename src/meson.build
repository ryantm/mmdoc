src = [
  'anchors.c',
  'arena.c',
  'asset.c',
  'build.c',
  'files.c',
  'highlight.c',
  'html.c',
  'inputs.c',
  'math.c',
  'md.c',
  'mkdir_p.c',
  'multi.c',
  'refs.c',
  'render.c',
  'single.c',
  'types.c',
]

shared_lib = static_library(
           'shared',
           src,
           dependencies : [
             threads
      ])

mmdoc_conf = configuration_data()
mmdoc_conf.set_quoted('MMDOC_VERSION', meson.project_version())

configure_file(input : 'mmdocconfig.h.in',
  output : 'mmdocconfig.h',
  configuration : mmdoc_conf)


mmdoc = executable('mmdoc',
                     [ 'mmdoc.c' ],
                     install : true,
                     pie : true,
                     link_with : [ shared_lib ])
