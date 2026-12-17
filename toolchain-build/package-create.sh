# Sourced by the packaging steps. package_create <dir> <out.hpkg> makes the
# package of <dir> with the Linux build of `package` ($PKG) of the build tree
# $G, and fails if the package carries any file attribute (none of these
# packages has one on purpose).
#
# That tool reads file attributes from its build tree's attribute emulation,
# $G/attributes/<inode>/, which keeps the attributes of deleted files: a
# staged file that gets a reused inode would carry another file's type,
# signature or icon into the package. So it runs with a private copy of the
# tree's libraries whose emulation uses an empty directory of this run (the
# path built into libroot_build.so swapped for one of the same length); the
# tree's database is neither read nor changed.
package_create() {
	local dir=$1 out=$2 w old new rc=0
	w=$(mktemp -d /tmp/package-create.XXXXXX)
	mkdir "$w/lib" && cp "$G"/objects/linux/lib/*.so "$w/lib/"
	old=$(grep -ao '/[[:alnum:]/._-]*/attributes' "$w/lib/libroot_build.so" | head -1)
	new="$w/a"; while [ ${#new} -lt ${#old} ]; do new="${new}a"; done
	if [ -z "$old" ] || [ ${#new} -ne ${#old} ]; then
		echo "cannot redirect the attribute database ($old)" >&2; rm -rf "$w"; return 1
	fi
	OLD_DB=$old NEW_DB=$new perl -0777 -pi -e 's/\Q$ENV{OLD_DB}\E\0/$ENV{NEW_DB}\0/' "$w/lib/libroot_build.so"
	grep -q "$new" "$w/lib/libroot_build.so" && mkdir "$new" || { rm -rf "$w"; return 1; }
	( cd "$dir" && LD_LIBRARY_PATH=$w/lib "$PKG" create -q "$out" ) || rc=$?
	if [ $rc = 0 ] && LD_LIBRARY_PATH=$w/lib "$PKG" list -a "$out" | grep -q '^ *<'; then
		echo "$out has file attributes:" >&2
		LD_LIBRARY_PATH=$w/lib "$PKG" list -a "$out" | grep -B1 '^ *<' >&2
		rc=1
	fi
	rm -rf "$w"
	return $rc
}
