"""Unpacks a Debian package, whose files are in an archive within an archive."""

def _debian_archive_impl(context):
    context.download_and_extract(url = context.attr.urls, sha256 = context.attr.sha256, type = "deb", output = "package")
    data = [file for file in context.path("package").readdir() if file.basename.startswith("data.tar.")]
    context.extract(data[0])
    context.delete("package")
    context.file("BUILD.bazel", context.attr.build_file_content)

debian_archive = repository_rule(
    implementation = _debian_archive_impl,
    attrs = {
        "build_file_content": attr.string(mandatory = True),
        "sha256": attr.string(mandatory = True),
        "urls": attr.string_list(mandatory = True),
    },
)
