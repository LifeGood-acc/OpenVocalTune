# Origin and licence of the audio in this directory

All clips are excerpts (4.5 s, 44.1 kHz, 16 bit, sample values unchanged) of **vocadito**, a dataset of solo singing.

- Authors: Rachel M. Bittner, Katherine Pasalo, Juan José Bosch, Gabriel Meseguer-Brocal, David Rubinstein (2021)
- Source: https://zenodo.org/records/5578807 , file `vocadito.zip`, md5 `dea40fd18f14d899643c4ba221b33a46` (verified after download)
- Licence: Creative Commons Attribution 4.0 International (CC BY 4.0), https://creativecommons.org/licenses/by/4.0/ ,
  read from the licence field (`cc-by-4.0`) of the authors' own Zenodo record on 2026-12-22.
  Note: the overview table in the documentation of the third-party loader `mirdata` shows a CC BY-NC-SA badge for this dataset;
  `mirdata/datasets/vocadito.py` in the same project says CC BY 4.0. The authors' record is the authority and says CC BY 4.0.
- Technical report: https://arxiv.org/abs/2110.05580

| File | Original | Start | Singer id | Changes |
|---|---|---|---|---|
| song_female_high.flac | Audio/vocadito_2.wav | 0.7 s | S2 | cut |
| song_female.flac | Audio/vocadito_38.wav | 10.7 s | S29 | cut |
| song_male.flac | Audio/vocadito_18.wav | 8.2 s | S13 | cut |
| song_male_low.flac | Audio/vocadito_4.wav | 11.7 s | S3 | cut |

`*.f0.csv` are the matching parts of the dataset's f0 annotations (seconds, Hz; 0 = unvoiced), same licence.
The clips are test material only; they must not be shipped inside the plug-in.
