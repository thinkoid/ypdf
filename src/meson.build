libypdf = static_library(
    'ypdf', [ 'character.cc', 'dict.cc', 'obj.cc', 'string.cc', 'decode.cc',
              'crypt.cc', 'doc.cc', 'pages.cc', 'acroform.cc', 'content.cc',
              'serialize.cc', 'writer.cc', 'form.cc' ],
    include_directories : includes,
    dependencies : libypdf_deps,
    install : not meson.is_subproject())
