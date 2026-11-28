"""An incremental `tools/vampos.py build` builds again each of the tree's own packages whose recipe (its os/package
folder) changed since its build folder was made (stale_recipes): Buildroot redoes no step it has a stamp for, so
q2ui-stb's added stb_image_write.h (f91825ca) never reached staging and q2ui's art.c failed to compile (z50)."""
import vampos


def tree(tmp_path, stb_files):
    pkgs = tmp_path/'os/package'
    for name, files in (('q2ui', {'q2ui.mk': 'Q2UI_DEPENDENCIES = q2ui-stb\n'}), ('q2ui-stb', stb_files)):
        (pkgs/name).mkdir(parents=True)
        for f, text in files.items():
            (pkgs/name/f).write_text(text)
    work = tmp_path/'out'
    for d in ('q2ui-stb-f056', 'q2ui-939d', 'sqlite-3.50', 'host-q2ui-stb-f056'):
        (work/'build'/d).mkdir(parents=True)
        (work/'build'/d/'.stamp_built').write_text('')
    return pkgs, work


OLD = {'q2ui-stb.mk': 'Q2UI_STB_EXTRA_DOWNLOADS = stb_image.h\n'}
NEW = {'q2ui-stb.mk': 'Q2UI_STB_EXTRA_DOWNLOADS = stb_image.h stb_image_write.h\n'}


def test_each_build_folder_belongs_to_its_longest_package_name(tmp_path):
    pkgs, work = tree(tmp_path, OLD)
    got = {d.name: h for d, h in vampos.recipe_builds(work, vampos.recipe_hashes(pkgs))}
    hashes = vampos.recipe_hashes(pkgs)
    assert got == {'q2ui-939d': hashes['q2ui'], 'q2ui-stb-f056': hashes['q2ui-stb'], 'host-q2ui-stb-f056': hashes['q2ui-stb']}


def test_a_changed_recipe_is_built_again_and_an_unchanged_one_kept(tmp_path):
    pkgs, work = tree(tmp_path, OLD)
    vampos.stamp_recipes(work, vampos.recipe_hashes(pkgs))
    assert vampos.stale_recipes(work, vampos.recipe_hashes(pkgs)) == []
    (pkgs/'q2ui-stb/q2ui-stb.mk').write_text(NEW['q2ui-stb.mk'])
    gone = vampos.stale_recipes(work, vampos.recipe_hashes(pkgs))
    assert sorted(gone) == ['host-q2ui-stb-f056', 'q2ui-stb-f056']
    assert not (work/'build/q2ui-stb-f056').exists() and (work/'build/q2ui-939d/.stamp_built').exists()
    assert (work/'build/sqlite-3.50/.stamp_built').exists(), "Buildroot's own packages are left to Buildroot"


def test_a_build_folder_from_before_the_stamps_is_built_again(tmp_path):
    pkgs, work = tree(tmp_path, NEW)
    assert sorted(vampos.stale_recipes(work, vampos.recipe_hashes(pkgs))) == ['host-q2ui-stb-f056', 'q2ui-939d', 'q2ui-stb-f056']
