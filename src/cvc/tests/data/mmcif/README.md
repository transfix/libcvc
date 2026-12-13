# PDBx/mmCIF fixtures

PDB entries in both of the archive's formats, as the RCSB serves them
(`https://files.rcsb.org/download/<ID>.cif` and `.pdb`, fetched 2026-12-12), for `mmcif_test`'s
A/B of `cvc::mol::read_mmcif` against `read_pdb`: both must give the same atoms, chains, residues,
coordinates and secondary structures. Each pair is the same release of its entry.

- `1grl_a.cif`, `1grl_a.pdb`: chain A of entry 1GRL, the bacterial chaperonin GroEL (4,182 atoms,
  no hetero groups; 133 helices and 77 strands over its seven chains). The current entry has seven
  chains (29,274 atoms); both files here keep only chain A's atoms: the `_atom_site` rows whose
  `auth_asym_id` is not `A`, and the ATOM, HETATM, ANISOU and TER lines whose column 22 is not `A`,
  are cut. Every other record of both files is the archive's, the other chains' helices and sheets
  included. (`examples/data/molecules/1grl.pdb` is the entry as distributed in 1995: older atom
  names, so not this A/B's.)
- `1bna.cif`, `1bna.pdb`: entry 1BNA, the Drew-Dickerson B-DNA dodecamer (566 atoms: 486 in two
  chains and 80 waters): nucleotide atom names with primes, which mmCIF quotes (`"O5'"`), and text
  fields.
- `1ejg.cif`, `1ejg.pdb`: entry 1EJG, crambin at 0.54 Å (843 atoms with their hydrogens): 381
  atoms with alternate locations, among them residues whose two locations are different residues
  (PRO and SER at 22, LEU and ILE at 25).
- `3ptb.cif`, `3ptb.pdb`: entry 3PTB, bovine trypsin with benzamidine (1,701 atoms, 72 of them
  hetero: calcium, the inhibitor and waters): chymotrypsinogen numbering, so 13 atoms in residues
  with insertion codes (184A, 188A, 221A); helices with classes 1 and 5, two seven-stranded sheets.
- `9dyz.cif`: entry 9DYZ, a cyclic peptide of mixed chirality (94 atoms), which the archive
  publishes only as mmCIF (`pdb_format_compatible` N): its author chain is `AAA`, three characters,
  and its `_atom_site` has a column past `pdbx_PDB_model_num`.

License: the PDB archive's files are free of copyright restrictions, under CC0 1.0 Universal
(public domain dedication). The wwPDB asks that users cite the structures' authors; see
THIRD_PARTY_NOTICES.md.
