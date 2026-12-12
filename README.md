# RDSI Sidecar Indexing Format For RDS/RData

This defines and implements a tabix-like external indexing format for fast, sub-O(nbytes) positional lookup and random access into serialized R objects.

In particular, given a pre-existing index, we achieve index lookup (target identification) in O(depth) for positional addressing and O(n_elts) for any-location scanning and predicate-filtering. Once identified, target subobject(s) can be extracted in O(target_bytes) for uncompressed and O(log nblocks) + O(blocksize + target_bytes) for serializations compressed with gzip or bgzip.

Index creation is O(nSEXPs) for uncompressed serializations and O(nbytes) for compressed serializations (same as deserialization, but with a much lower constant factor and minimal memory usage due to ignoring atomic vector payloads and not instantiating full SEXPs). 

A subset of Xpath's addressing grammar is
supported for declaring position in the 
nested serialized structure.

## Serialization Formats

Both RDS and RData file types will be supported. 

Initial support will be for uncompressed serialization, with block-seek for two cases coming next:
- zran indexing for unmodified gzip-compressed serializations
- bgzip indexing for files processed into bgzip (or emitted directly in it in the future).

## Index Format

While I will eventually fully document this, right now the definitive reference for the structure of the index is the rdsi_*_t structs in src/indexrds.h. 

## RDSIPath indexing grammar
I intend to support:
- axes: /, //
- element names (/name, //name)
- wildcard elements (/*, //*, /*/name, etc)
- attribute names (/@attr, //@attr)
- element indices ([1], [2], [n])
- existence predicates [col1]
- comparison predicates [@type = "REALSXP"] for = (== as convenience alias), !=, >=, >, <=, <
- compound predicates [col1 = "value" and col2 = "value"] for 'and' and 'or' (possible && and || aliases) 
- chained predicates (col1 = "value"][3])
- data slicing for atomic data types (e.g. integer vectors) ([1:10])

## Access

Index-based interrogation and access will be available at both the R and C levels eventually. C level access will come first.

## AI Usage

All primary code written by me (Gabe Becker). 

LLMs were used for design, code, and documentation review, and to generate test code and cases.
