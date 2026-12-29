use std::{env, path::PathBuf};
fn main() {
    let mut list = pipl::build_pipl(vec![
        pipl::Property::Kind(pipl::PIPLType::AEGeneral),
        pipl::Property::Name("Blood Encoder"),
        pipl::Property::Category("General Plugin"),
        pipl::Property::CodeMacARM64("EntryPointFunc"),
    ])
    .expect("PiPL");
    // macOS AE 27 loads general extensions under the AEgx kind. The 0.1.1
    // generic builder emits AEgp for this field. Replace only our Kind field.
    assert_eq!(&list[8..16], b"8BIMkind");
    assert_eq!(&list[24..28], b"AEgp");
    list[24..28].copy_from_slice(b"AEgx");
    let output = PathBuf::from(env::var_os("OUT_DIR").unwrap()).join("../../../blood_menu.rsrc");
    pipl::produce_resource(&list, output.to_str());
}
