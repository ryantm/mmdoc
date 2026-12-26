exe = executable('unittest', ['test.c'],
                 link_with : [ shared_lib ])

test_conf = configuration_data()
test_conf.set_quoted('TEST_EXAMPLE_DIR', meson.current_source_dir() + '/example/')

configure_file(input : 'testconfig.h.in',
  output : 'testconfig.h',
  configuration : test_conf)

markdown_exe = executable('markdown_test', ['markdown.c'])
commonmark_exe = executable('commonmark_test', ['commonmark.c'],
                            link_with : [ shared_lib ])
math_exe = executable('math_test', ['math_test.c'],
                      link_with : [ shared_lib ])

test('unittest', exe)
test('markdown', markdown_exe, args : [mmdoc])
test('commonmark', commonmark_exe,
     args : [meson.current_source_dir() + '/commonmark_0_31_2.json'])
test('math', math_exe,
     args : [
       meson.current_source_dir() + '/math_latex2mathml_suite.json',
       meson.current_source_dir() + '/math_mathjax_suite.json',
       meson.current_source_dir() + '/math_temml_suite.json',
     ])
